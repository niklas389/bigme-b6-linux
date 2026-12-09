// SPDX-License-Identifier: GPL-2.0
/*
 * b6-consys: MT6765 CONNSYS (WiFi/BT) power control for the Bigme B6 (docs/wifi-mainline.md).
 *
 * Steps W1 (power + chip ID) and W3a (CONNSYS MCU boot from the shared memory). Order as the stock driver
 * (wmt_drv mtk_wcn_consys_hw_reg_ctrl + mt6765.c, traced on V1 2026-12-09):
 *   1. VCN18 1.8 V, VCN33 (BT path) 3.3 V; A-die interface pins to CONN mode ("on" pin state); 150 us
 *   2. VCN28 2.8 V                                     (stock: HW mode first; here SW mode, see below)
 *   3. CONNSYS MCU reset asserted (TOPRGU SWSYSRST bit 12)
 *   4. CONN power domain on (SPM + bus protection, mtk-pm-domains), 10 us
 *   5. poll IP version (top_misc_off + 0x10) for 0x10020300, 10 x 20 ms; read conf/HW/FW IDs
 *   W3a only (power = 2):
 *   6. ROM patches into the shared memory (EMI): soc1_0_ram_{mcu,bt,wifi}_1_1_hdr.bin without their 48-byte
 *      header, at the offset from the header's patch address (& 0xffff00): mcu 0, bt 0x80000, wifi 0x140000
 *   7. MCU ROM delsel (mcu + 0x114 low half = 0x17), EMI control bits (mcu + 0x150 |= bits 0, 15, 21)
 *   8. MCU reset released; poll mcu + 0x600 for 0x1d1e (MCU up), 10 x 20 ms
 * At probe: shared memory (reserved, 4 MB, 16 MB aligned) cleared; CONN-to-AP remap in infracfg (0x380 bits 11:0 =
 * base >> 24; 0x388 bits 27:16 = 0x010 for the peripheral window), as the stock driver at probe.
 * Power-off in reverse; the MCU reset is released after the domain is off (as found at boot).
 * CONNSYS registers are accessed only while the power domain is on (pm_runtime active): an access to a
 * powered-off CONNSYS register would hang the bus.
 * Not done: VCN28 HW mode (PMIC op-mode registers 0x1b8c/0x1b94), the A-die pin driving strength, the
 * MT6357 LDO OC-interrupt unmask (0x18d0) of the stock regulator driver, EMI MPU region (stock: region 25 via
 * the 4.19 EMI driver; unknown whether CONNSYS needs it on mainline - W3a shows it).
 *
 * debugfs b6consys/: "power" (write 1 = on + IDs, 2 = on + IDs + MCU boot, 0 = off; read = state),
 * "ids" (last result).
 */
#include <linux/debugfs.h>
#include <linux/delay.h>
#include <linux/firmware.h>
#include <linux/io.h>
#include <linux/mfd/syscon.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/of_reserved_mem.h>
#include <linux/pinctrl/consumer.h>
#include <linux/platform_device.h>
#include <linux/pm_runtime.h>
#include <linux/regmap.h>
#include <linux/regulator/consumer.h>
#include <linux/reset.h>
#include <linux/unaligned.h>

#define TOP_MISC_IP_VER		0x10
#define TOP_MISC_CONF_ID	0x1c
#define MCU_HW_ID		0x00
#define MCU_FW_ID		0x04
#define MCU_ROM_DELSEL		0x114
#define MCU_ROM_DELSEL_VAL	0x17
#define MCU_SW_IRQ		0x150
#define MCU_EMI_CTRL_BITS	(BIT(0) | BIT(15) | BIT(21))
#define MCU_BOOT_STATE		0x600
#define MCU_BOOT_DONE		0x1d1e
#define IP_VER_MT6765		0x10020300
#define POLL_TRIES		10
#define POLL_WAIT_MS		20

#define INFRA_CONN2AP_REMAP	0x380		/* bits 11:0 = EMI base >> 24 */
#define INFRA_CONN2AP_PERI	0x388		/* bits 27:16 = 0x10003000 >> 24 */
#define EMI_SIZE		SZ_4M

#define PATCH_HDR_LEN		48
#define PATCH_HDR_ADDR		24		/* u32 LE patch address; EMI offset = addr & 0xffff00 */

static const char *const rom_patches[] = {
	"soc1_0_ram_mcu_1_1_hdr.bin", "soc1_0_ram_bt_1_1_hdr.bin", "soc1_0_ram_wifi_1_1_hdr.bin",
};

struct b6_consys {
	struct device *dev;
	void __iomem *mcu, *misc;
	struct regulator *vcn18, *vcn28, *vcn33;
	struct reset_control *rst;
	struct pinctrl *pins;
	struct pinctrl_state *pins_on, *pins_off;
	phys_addr_t emi_base;
	void *emi;
	struct mutex lock;
	int on;
	int tries, boot_tries;
	u32 ip_ver, conf_id, hw_id, fw_id, boot_state;
	struct dentry *dbg;
};

static void pins(struct b6_consys *c, bool on)
{
	struct pinctrl_state *s = on ? c->pins_on : c->pins_off;

	if (c->pins && !IS_ERR_OR_NULL(s) && pinctrl_select_state(c->pins, s))
		dev_warn(c->dev, "pin state %s failed\n", on ? "on" : "off");
}

static void consys_off(struct b6_consys *c)
{
	pm_runtime_put_sync(c->dev);
	reset_control_deassert(c->rst);
	regulator_disable(c->vcn28);
	pins(c, false);
	regulator_disable(c->vcn33);
	regulator_disable(c->vcn18);
	c->on = 0;
	dev_info(c->dev, "off\n");
}

/* step 6: ROM patches into the shared memory; the domain is on, the MCU still in reset */
static int load_rom_patches(struct b6_consys *c)
{
	const struct firmware *fw;
	u32 addr, off, len;
	int i, ret;

	for (i = 0; i < ARRAY_SIZE(rom_patches); i++) {
		ret = request_firmware(&fw, rom_patches[i], c->dev);
		if (ret) {
			dev_err(c->dev, "%s: %d\n", rom_patches[i], ret);
			return ret;
		}
		if (fw->size <= PATCH_HDR_LEN || memcmp(fw->data + 16, "ALPS", 4)) {
			dev_err(c->dev, "%s: no ROM patch header\n", rom_patches[i]);
			release_firmware(fw);
			return -EINVAL;
		}
		addr = get_unaligned_le32(fw->data + PATCH_HDR_ADDR);
		off = addr & 0xffff00;
		len = fw->size - PATCH_HDR_LEN;
		if (off + len > EMI_SIZE) {
			dev_err(c->dev, "%s: 0x%x + 0x%x beyond the shared memory\n", rom_patches[i], off, len);
			release_firmware(fw);
			return -EINVAL;
		}
		memcpy(c->emi + off, fw->data + PATCH_HDR_LEN, len);
		dev_info(c->dev, "%s: %u bytes at EMI +0x%x (built %.15s)\n", rom_patches[i], len, off, fw->data);
		release_firmware(fw);
	}
	wmb();
	return 0;
}

static int consys_on(struct b6_consys *c, int mode)
{
	u32 v;
	int ret, i;

	ret = regulator_enable(c->vcn18);
	if (ret)
		return ret;
	ret = regulator_enable(c->vcn33);
	if (ret)
		goto err_vcn18;
	pins(c, true);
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
	c->on = 1;
	c->ip_ver = 0;
	for (i = 0; i < POLL_TRIES; i++) {
		c->ip_ver = readl(c->misc + TOP_MISC_IP_VER);
		if (c->ip_ver == IP_VER_MT6765)
			break;
		msleep(POLL_WAIT_MS);
	}
	c->tries = min(i + 1, POLL_TRIES);
	c->conf_id = readl(c->misc + TOP_MISC_CONF_ID);
	c->hw_id = readl(c->mcu + MCU_HW_ID);
	c->fw_id = readl(c->mcu + MCU_FW_ID);
	dev_info(c->dev, "on: ip_ver 0x%08x (%d tries) conf 0x%x hw 0x%x fw 0x%x%s\n", c->ip_ver, c->tries,
		 c->conf_id, c->hw_id, c->fw_id, c->ip_ver == IP_VER_MT6765 ? "" : " - unexpected");
	if (mode < 2)
		return 0;
	if (c->ip_ver != IP_VER_MT6765 || !c->emi) {
		dev_err(c->dev, "no MCU boot: %s\n", c->emi ? "chip ID" : "no shared memory");
		return 0;
	}
	if (load_rom_patches(c))
		return 0;
	v = readl(c->mcu + MCU_ROM_DELSEL);
	writel((v & 0xffff0000) | MCU_ROM_DELSEL_VAL, c->mcu + MCU_ROM_DELSEL);
	writel(readl(c->mcu + MCU_SW_IRQ) | MCU_EMI_CTRL_BITS, c->mcu + MCU_SW_IRQ);
	reset_control_deassert(c->rst);
	c->on = 2;
	for (i = 0; i < POLL_TRIES; i++) {
		c->boot_state = readl(c->mcu + MCU_BOOT_STATE);
		if (c->boot_state == MCU_BOOT_DONE)
			break;
		msleep(POLL_WAIT_MS);
	}
	c->boot_tries = min(i + 1, POLL_TRIES);
	dev_info(c->dev, "MCU boot: state 0x%x (%d tries)%s\n", c->boot_state, c->boot_tries,
		 c->boot_state == MCU_BOOT_DONE ? "" : " - not up");
	return 0;

err_rst:
	reset_control_deassert(c->rst);
err_vcn28:
	regulator_disable(c->vcn28);
err_vcn33:
	pins(c, false);
	regulator_disable(c->vcn33);
err_vcn18:
	regulator_disable(c->vcn18);
	return ret;
}

static ssize_t power_write(struct file *f, const char __user *ub, size_t len, loff_t *pos)
{
	struct b6_consys *c = f->private_data;
	unsigned int want;
	int ret;

	ret = kstrtouint_from_user(ub, len, 0, &want);
	if (ret)
		return ret;
	if (want > 2)
		return -EINVAL;
	mutex_lock(&c->lock);
	if (want && !c->on)
		ret = consys_on(c, want);
	else if (!want && c->on)
		consys_off(c);
	else
		ret = -EBUSY;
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
	char t[192];
	int n;

	mutex_lock(&c->lock);
	n = scnprintf(t, sizeof(t), "ip_ver 0x%08x tries %d conf 0x%x hw 0x%x fw 0x%x boot 0x%x tries %d emi %pa\n",
		      c->ip_ver, c->tries, c->conf_id, c->hw_id, c->fw_id, c->boot_state, c->boot_tries,
		      &c->emi_base);
	mutex_unlock(&c->lock);
	return simple_read_from_buffer(ub, len, pos, t, n);
}

static const struct file_operations power_fops = {
	.owner = THIS_MODULE, .open = simple_open, .read = power_read, .write = power_write,
};
static const struct file_operations ids_fops = { .owner = THIS_MODULE, .open = simple_open, .read = ids_read };

/* shared memory and the CONN-to-AP remap, as the stock driver at probe (wmt_allocate_connsys_emi) */
static int emi_setup(struct b6_consys *c)
{
	struct device_node *np;
	struct reserved_mem *rmem;
	struct regmap *infra;
	int ret;

	np = of_parse_phandle(c->dev->of_node, "memory-region", 0);
	if (!np)
		return -ENODEV;
	rmem = of_reserved_mem_lookup(np);
	of_node_put(np);
	if (!rmem || rmem->size < EMI_SIZE || rmem->base & (SZ_16M - 1) || rmem->base >> 24 > 0xfff)
		return -EINVAL;
	infra = syscon_regmap_lookup_by_phandle(c->dev->of_node, "mediatek,infracfg");
	if (IS_ERR(infra))
		return PTR_ERR(infra);
	c->emi = devm_memremap(c->dev, rmem->base, EMI_SIZE, MEMREMAP_WC);
	if (IS_ERR(c->emi)) {
		ret = PTR_ERR(c->emi);
		c->emi = NULL;
		return ret;
	}
	c->emi_base = rmem->base;
	memset(c->emi, 0, EMI_SIZE);
	ret = regmap_update_bits(infra, INFRA_CONN2AP_REMAP, 0xfff, rmem->base >> 24);
	if (!ret)
		ret = regmap_update_bits(infra, INFRA_CONN2AP_PERI, 0x0fff0000, (0x10003000 >> 24) << 16);
	return ret;
}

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
	c->pins = devm_pinctrl_get(dev);
	if (IS_ERR(c->pins)) {
		c->pins = NULL;
	} else {
		c->pins_on = pinctrl_lookup_state(c->pins, "on");
		c->pins_off = pinctrl_lookup_state(c->pins, "off");
	}
	ret = emi_setup(c);
	if (ret)
		dev_warn(dev, "no shared memory (%d): W1 only\n", ret);
	ret = devm_pm_runtime_enable(dev);
	if (ret)
		return ret;
	platform_set_drvdata(pdev, c);
	c->dbg = debugfs_create_dir("b6consys", NULL);
	debugfs_create_file("power", 0600, c->dbg, c, &power_fops);
	debugfs_create_file("ids", 0400, c->dbg, c, &ids_fops);
	dev_info(dev, "ready (off), shared memory %pa\n", &c->emi_base);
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

MODULE_DESCRIPTION("Bigme B6 MT6765 CONNSYS power control (W1, W3a)");
MODULE_LICENSE("GPL");
