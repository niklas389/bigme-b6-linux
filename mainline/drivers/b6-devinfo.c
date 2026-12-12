// SPDX-License-Identifier: GPL-2.0-only
/*
 * Bigme B6 (MT6765): the eFuse copy ("devinfo") LK passes in /chosen/atag,devinfo, as a read-only nvmem device.
 * The eFuse block itself (0x11c50000) reads as zeros from Linux (#118); the stock kernel uses this LK copy too
 * (get_devinfo_with_index). Layout (little-endian u32): word 0 = count N, then N data words; nvmem offset 4 * i =
 * stock devinfo index i (e.g. thermal calibration: indices 100-102 = offset 0x190, as V1's log; CPU segment: 30).
 */
#include <linux/err.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/nvmem-provider.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/slab.h>
#include <linux/string.h>

struct b6_devinfo {
	u8 *data;
	size_t size;
};

static int b6_devinfo_read(void *priv, unsigned int off, void *val, size_t bytes)
{
	struct b6_devinfo *d = priv;

	if (off >= d->size || bytes > d->size - off)
		return -EINVAL;
	memcpy(val, d->data + off, bytes);
	return 0;
}

static int b6_devinfo_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct nvmem_config cfg = { };
	struct device_node *chosen;
	struct b6_devinfo *d;
	const __le32 *prop;
	int len;
	u32 n;

	chosen = of_find_node_by_path("/chosen");
	if (!chosen)
		return -ENODEV;
	prop = of_get_property(chosen, "atag,devinfo", &len);
	of_node_put(chosen);
	if (!prop || len < 8)
		return dev_err_probe(dev, -ENODEV, "no /chosen/atag,devinfo from LK\n");
	n = le32_to_cpu(prop[0]);
	if (n == 0 || (size_t)len < 4 + 4 * (size_t)n)
		return dev_err_probe(dev, -EINVAL, "atag,devinfo: count %u, %d bytes\n", n, len);

	d = devm_kzalloc(dev, sizeof(*d), GFP_KERNEL);
	if (!d)
		return -ENOMEM;
	d->size = 4 * n;
	d->data = devm_kmemdup(dev, prop + 1, d->size, GFP_KERNEL);
	if (!d->data)
		return -ENOMEM;

	cfg.dev = dev;
	cfg.name = "b6-devinfo";
	cfg.id = NVMEM_DEVID_NONE;
	cfg.read_only = true;
	cfg.add_legacy_fixed_of_cells = true;	/* cells are child nodes (calib@190, segment@78) */
	cfg.root_only = true;
	cfg.word_size = 4;
	cfg.stride = 4;
	cfg.size = d->size;
	cfg.priv = d;
	cfg.reg_read = b6_devinfo_read;
	dev_info(dev, "%u words from LK\n", n);
	return PTR_ERR_OR_ZERO(devm_nvmem_register(dev, &cfg));
}

static const struct of_device_id b6_devinfo_of_match[] = {
	{ .compatible = "b6,lk-devinfo" },
	{ }
};

static struct platform_driver b6_devinfo_driver = {
	.probe = b6_devinfo_probe,
	.driver = {
		.name = "b6-devinfo",
		.of_match_table = b6_devinfo_of_match,
	},
};
builtin_platform_driver(b6_devinfo_driver);
