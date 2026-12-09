// SPDX-License-Identifier: GPL-2.0
/*
 * b6-consys: MT6765 CONNSYS (WiFi/BT) power control for the Bigme B6, step W1 (docs/wifi-mainline.md).
 *
 * W1 only: switch the subsystem on as the stock driver does up to its chip-ID check, read the IDs, switch it
 * off again. No firmware, no EMI, no BTIF, no CONNSYS MCU released from reset.
 *
 * Power-on, in the stock order (wmt_drv mtk_wcn_consys_hw_reg_ctrl, traced on V1 2026-12-09):
 *   1. VCN18 1.8 V, VCN33 (BT path) 3.3 V, 150 us     (stock: consys_hw_vcn18_ctrl)
 *   2. VCN28 2.8 V                                     (stock: HW mode first; here SW mode, see below)
 *   3. CONNSYS MCU reset asserted (TOPRGU SWSYSRST bit 12)
 *   4. CONN power domain on (SPM + bus protection, mtk-pm-domains), 10 us
 *   5. poll IP version (top_misc_off + 0x10) for 0x10020300, 10 x 20 ms; read conf/HW/FW IDs
 * Power-off in reverse; the MCU reset is released after the domain is off (as found at boot).
 * The ID registers are read only while the domain reports on (pm_runtime active): a read of a powered-off
 * CONNSYS register would hang the bus.
 * Not done (deliberately, W1): VCN28 HW mode (PMIC op-mode registers 0x1b8c/0x1b94), the A-die pinmux,
 * EMI remap, the MT6357 LDO OC-interrupt unmask (0x18d0) that the stock regulator driver adds.
 *
 * debugfs b6consys/: "power" (write 1 = on + ID check, 0 = off; read = state), "ids" (last result).
 */
#include <linux/debugfs.h>
#include <linux/delay.h>
#include <linux/io.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/pm_runtime.h>
#include <linux/regulator/consumer.h>
#include <linux/reset.h>

#define TOP_MISC_IP_VER		0x10
#define TOP_MISC_CONF_ID	0x1c
#define MCU_HW_ID		0x00
#define MCU_FW_ID		0x04
#define IP_VER_MT6765		0x10020300
#define CHIPID_TRIES		10
#define CHIPID_WAIT_MS		20

struct b6_consys {
	struct device *dev;
	void __iomem *mcu, *misc;
	struct regulator *vcn18, *vcn28, *vcn33;
	struct reset_control *rst;
	struct mutex lock;
	bool on;
	int tries;
	u32 ip_ver, conf_id, hw_id, fw_id;
	struct dentry *dbg;
};

static void consys_off(struct b6_consys *c)
{
	pm_runtime_put_sync(c->dev);
	reset_control_deassert(c->rst);
	regulator_disable(c->vcn28);
	regulator_disable(c->vcn33);
	regulator_disable(c->vcn18);
	c->on = false;
	dev_info(c->dev, "off\n");
}

static int consys_on(struct b6_consys *c)
{
	int ret, i;

	ret = regulator_enable(c->vcn18);
	if (ret)
		return ret;
	ret = regulator_enable(c->vcn33);
	if (ret)
		goto err_vcn18;
	udelay(150);
	ret = regulator_enable(c->vcn28);
	if (ret)
		goto err_vcn33;
	ret = reset_control_assert(c->rst);
	if (ret)
		goto err_vcn28;
	ret = pm_runtime_resume_and_get(c->dev);
	if (ret) {
		dev_err(c->dev, "power domain on failed: %d\n", ret);
		goto err_rst;
	}
	udelay(10);
	c->on = true;
	c->ip_ver = 0;
	for (i = 0; i < CHIPID_TRIES; i++) {
		c->ip_ver = readl(c->misc + TOP_MISC_IP_VER);
		if (c->ip_ver == IP_VER_MT6765)
			break;
		msleep(CHIPID_WAIT_MS);
	}
	c->tries = min(i + 1, CHIPID_TRIES);
	c->conf_id = readl(c->misc + TOP_MISC_CONF_ID);
	c->hw_id = readl(c->mcu + MCU_HW_ID);
	c->fw_id = readl(c->mcu + MCU_FW_ID);
	dev_info(c->dev, "on: ip_ver 0x%08x (%d tries) conf 0x%x hw 0x%x fw 0x%x%s\n", c->ip_ver, c->tries,
		 c->conf_id, c->hw_id, c->fw_id, c->ip_ver == IP_VER_MT6765 ? "" : " - unexpected");
	return 0;

err_rst:
	reset_control_deassert(c->rst);
err_vcn28:
	regulator_disable(c->vcn28);
err_vcn33:
	regulator_disable(c->vcn33);
err_vcn18:
	regulator_disable(c->vcn18);
	return ret;
}

static ssize_t power_write(struct file *f, const char __user *ub, size_t len, loff_t *pos)
{
	struct b6_consys *c = f->private_data;
	bool want;
	int ret;

	ret = kstrtobool_from_user(ub, len, &want);
	if (ret)
		return ret;
	mutex_lock(&c->lock);
	if (want && !c->on)
		ret = consys_on(c);
	else if (!want && c->on)
		consys_off(c);
	mutex_unlock(&c->lock);
	return ret ?: len;
}

static ssize_t power_read(struct file *f, char __user *ub, size_t len, loff_t *pos)
{
	struct b6_consys *c = f->private_data;
	char t[4];

	return simple_read_from_buffer(ub, len, pos, t, scnprintf(t, sizeof(t), "%d\n", c->on));
}

static ssize_t ids_read(struct file *f, char __user *ub, size_t len, loff_t *pos)
{
	struct b6_consys *c = f->private_data;
	char t[128];
	int n;

	mutex_lock(&c->lock);
	n = scnprintf(t, sizeof(t), "ip_ver 0x%08x tries %d conf 0x%x hw 0x%x fw 0x%x\n", c->ip_ver, c->tries,
		      c->conf_id, c->hw_id, c->fw_id);
	mutex_unlock(&c->lock);
	return simple_read_from_buffer(ub, len, pos, t, n);
}

static const struct file_operations power_fops = {
	.owner = THIS_MODULE, .open = simple_open, .read = power_read, .write = power_write,
};
static const struct file_operations ids_fops = { .owner = THIS_MODULE, .open = simple_open, .read = ids_read };

static int b6_consys_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct b6_consys *c;
	int ret;

	c = devm_kzalloc(dev, sizeof(*c), GFP_KERNEL);
	if (!c)
		return -ENOMEM;
	c->dev = dev;
	mutex_init(&c->lock);
	c->mcu = devm_platform_ioremap_resource_byname(pdev, "mcu");
	if (IS_ERR(c->mcu))
		return PTR_ERR(c->mcu);
	c->misc = devm_platform_ioremap_resource_byname(pdev, "top-misc");
	if (IS_ERR(c->misc))
		return PTR_ERR(c->misc);
	c->vcn18 = devm_regulator_get(dev, "vcn18");
	if (IS_ERR(c->vcn18))
		return dev_err_probe(dev, PTR_ERR(c->vcn18), "vcn18\n");
	c->vcn28 = devm_regulator_get(dev, "vcn28");
	if (IS_ERR(c->vcn28))
		return dev_err_probe(dev, PTR_ERR(c->vcn28), "vcn28\n");
	c->vcn33 = devm_regulator_get(dev, "vcn33");
	if (IS_ERR(c->vcn33))
		return dev_err_probe(dev, PTR_ERR(c->vcn33), "vcn33\n");
	c->rst = devm_reset_control_get_exclusive(dev, "mcu");
	if (IS_ERR(c->rst))
		return dev_err_probe(dev, PTR_ERR(c->rst), "mcu reset\n");
	ret = devm_pm_runtime_enable(dev);
	if (ret)
		return ret;
	platform_set_drvdata(pdev, c);
	c->dbg = debugfs_create_dir("b6consys", NULL);
	debugfs_create_file("power", 0600, c->dbg, c, &power_fops);
	debugfs_create_file("ids", 0400, c->dbg, c, &ids_fops);
	dev_info(dev, "ready (off)\n");
	return 0;
}

static void b6_consys_remove(struct platform_device *pdev)
{
	struct b6_consys *c = platform_get_drvdata(pdev);

	debugfs_remove_recursive(c->dbg);
	mutex_lock(&c->lock);
	if (c->on)
		consys_off(c);
	mutex_unlock(&c->lock);
}

static void b6_consys_shutdown(struct platform_device *pdev)
{
	struct b6_consys *c = platform_get_drvdata(pdev);

	mutex_lock(&c->lock);
	if (c->on)
		consys_off(c);
	mutex_unlock(&c->lock);
}

static const struct of_device_id b6_consys_of_match[] = {
	{ .compatible = "bigme,b6-consys" },
	{ }
};
MODULE_DEVICE_TABLE(of, b6_consys_of_match);

static struct platform_driver b6_consys_driver = {
	.probe = b6_consys_probe,
	.remove = b6_consys_remove,
	.shutdown = b6_consys_shutdown,
	.driver = { .name = "b6-consys", .of_match_table = b6_consys_of_match },
};
module_platform_driver(b6_consys_driver);

MODULE_DESCRIPTION("Bigme B6 MT6765 CONNSYS power control (W1)");
MODULE_LICENSE("GPL");
