// SPDX-License-Identifier: GPL-2.0-only
/*
 * Bigme B6 e-ink panel (docs/eink-engine.md, E2): the panel behind the ICN6211 is driven by a software TCON, so
 * the DSI link carries electrical frames (432 x 1089, 3 bytes per clock: drive data of 4 pixels + control lines),
 * not pixels. With the e-ink engine (CONFIG_DRM_MEDIATEK_EINK) this panel reports the logical mode the user draws
 * in, 1072 x 1448 portrait; the engine's CRTC mode_fixup replaces it with the hardware timing from the DT node's
 * panel-timing (b6_eink_panel_hw_mode). Without the engine it reports the hardware timing, like panel-dpi.
 *
 * DT: compatible "bigme,b6-eink-panel", width-mm, height-mm, panel-timing (432 x 1089), port.
 * No supplies and no power control: the panel voltages come only from the TPS65185 (b6-epd-pmic).
 */
#include <linux/b6-eink.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>

#include <drm/drm_connector.h>
#include <drm/drm_modes.h>
#include <drm/drm_panel.h>

#define HW_W	432
#define HW_H	1089
#define LOG_W	1072
#define LOG_H	1448

struct b6panel {
	struct drm_panel panel;
	struct drm_display_mode hw;
	u32 width_mm, height_mm;
};

static struct b6panel *the_panel;

/* the hardware timing (432 x 1089) for the e-ink CRTC's mode_fixup */
int b6_eink_panel_hw_mode(struct drm_display_mode *m)
{
	struct b6panel *p = READ_ONCE(the_panel);

	if (!p)
		return -EPROBE_DEFER;
	drm_mode_copy(m, &p->hw);
	return 0;
}
EXPORT_SYMBOL_GPL(b6_eink_panel_hw_mode);

/* the logical mode: panel size, same pixel clock and porches as the hardware timing */
void b6_eink_panel_logical_mode(const struct drm_display_mode *hw, struct drm_display_mode *m)
{
	memset(m, 0, sizeof(*m));
	m->clock = hw->clock;
	m->hdisplay = LOG_W;
	m->hsync_start = LOG_W + (hw->hsync_start - hw->hdisplay);
	m->hsync_end = LOG_W + (hw->hsync_end - hw->hdisplay);
	m->htotal = LOG_W + (hw->htotal - hw->hdisplay);
	m->vdisplay = LOG_H;
	m->vsync_start = LOG_H + (hw->vsync_start - hw->vdisplay);
	m->vsync_end = LOG_H + (hw->vsync_end - hw->vdisplay);
	m->vtotal = LOG_H + (hw->vtotal - hw->vdisplay);
	m->flags = hw->flags;
	m->type = DRM_MODE_TYPE_DRIVER | DRM_MODE_TYPE_PREFERRED;
	drm_mode_set_name(m);
}
EXPORT_SYMBOL_GPL(b6_eink_panel_logical_mode);

static int b6panel_get_modes(struct drm_panel *panel, struct drm_connector *connector)
{
	struct b6panel *p = container_of(panel, struct b6panel, panel);
	struct drm_display_mode *m = drm_mode_create(connector->dev);

	if (!m)
		return 0;
	if (IS_ENABLED(CONFIG_DRM_MEDIATEK_EINK)) {
		b6_eink_panel_logical_mode(&p->hw, m);
	} else {
		drm_mode_copy(m, &p->hw);
		m->type = DRM_MODE_TYPE_DRIVER | DRM_MODE_TYPE_PREFERRED;
		drm_mode_set_name(m);
	}
	drm_mode_probed_add(connector, m);
	connector->display_info.width_mm = p->width_mm;
	connector->display_info.height_mm = p->height_mm;
	return 1;
}

static const struct drm_panel_funcs b6panel_funcs = {
	.get_modes = b6panel_get_modes,
};

static int b6panel_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct b6panel *p;
	int ret;

	p = devm_drm_panel_alloc(dev, struct b6panel, panel, &b6panel_funcs, DRM_MODE_CONNECTOR_DPI);
	if (IS_ERR(p))
		return PTR_ERR(p);
	ret = of_get_drm_panel_display_mode(dev->of_node, &p->hw, NULL);
	if (ret)
		return dev_err_probe(dev, ret, "panel-timing\n");
	if (p->hw.hdisplay != HW_W || p->hw.vdisplay != HW_H)
		return dev_err_probe(dev, -EINVAL, "panel-timing %ux%u, need %ux%u\n",
				     p->hw.hdisplay, p->hw.vdisplay, HW_W, HW_H);
	of_property_read_u32(dev->of_node, "width-mm", &p->width_mm);
	of_property_read_u32(dev->of_node, "height-mm", &p->height_mm);
	drm_panel_add(&p->panel);
	platform_set_drvdata(pdev, p);
	WRITE_ONCE(the_panel, p);
	dev_info(dev, "hardware %ux%u, user mode %s\n", HW_W, HW_H,
		 IS_ENABLED(CONFIG_DRM_MEDIATEK_EINK) ? "1072x1448 (e-ink engine)" : "432x1089");
	return 0;
}

static void b6panel_remove(struct platform_device *pdev)
{
	struct b6panel *p = platform_get_drvdata(pdev);

	WRITE_ONCE(the_panel, NULL);
	drm_panel_remove(&p->panel);
}

static const struct of_device_id b6panel_of_match[] = {
	{ .compatible = "bigme,b6-eink-panel" },
	{ }
};
MODULE_DEVICE_TABLE(of, b6panel_of_match);

static struct platform_driver b6panel_driver = {
	.probe = b6panel_probe,
	.remove = b6panel_remove,
	.driver = {
		.name = "panel-b6-eink",
		.of_match_table = b6panel_of_match,
	},
};
module_platform_driver(b6panel_driver);

MODULE_DESCRIPTION("Bigme B6 e-ink panel (software TCON)");
MODULE_LICENSE("GPL");
