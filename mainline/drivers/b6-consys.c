// SPDX-License-Identifier: GPL-2.0
/*
 * b6-consys: MT6765 CONNSYS (WiFi/BT) power control for the Bigme B6 (docs/wifi-mainline.md).
 *
 * Steps W1 (power + chip ID), W3a (CONNSYS MCU boot from the shared memory) and W3b (BTIF link, STP framing,
 * WMT bring-up). Order as the stock driver (wmt_drv mtk_wcn_consys_hw_reg_ctrl + mt6765.c, traced on V1
 * 2026-12-09):
 *   1. VCN18 1.8 V, VCN33 (BT path) 3.3 V; A-die interface pins to CONN mode ("on" pin state); 150 us
 *   2. VCN28 2.8 V                                     (stock: HW mode first; here SW mode, see below)
 *   3. CONNSYS MCU reset asserted (TOPRGU SWSYSRST bit 12)
 *   4. CONN power domain on (SPM + bus protection, mtk-pm-domains), 10 us
 *   5. poll IP version (top_misc_off + 0x10) for 0x10020300, 10 x 20 ms; read conf/HW/FW IDs
 *   W3a (power >= 2):
 *   6. ROM patches into the shared memory (EMI): soc1_0_ram_{mcu,bt,wifi}_1_1_hdr.bin without their 48-byte
 *      header, at the offset from the header's patch address (& 0xffff00): mcu 0, bt 0x80000, wifi 0x140000
 *   7. MCU ROM delsel (mcu + 0x114 low half = 0x17), EMI control bits (mcu + 0x150 |= bits 0, 15, 21)
 *   8. MCU reset released; poll mcu + 0x600 for 0x1d1e (MCU up), 10 x 20 ms
 *   W3b (power = 3):
 *   9. BTIF (0x1100c000) in PIO mode as the stock hal_btif_hw_init: TX polled, RX by interrupt
 *  10. WMT sequence of the stock cold start (W2 trace), STP plain frames until SET_STP, full STP after it;
 *      the MCU patch goes over BTIF as PDA download (raw, 1000-byte fragments). No PSM (the chip stays awake).
 * At probe: shared memory (reserved, 4 MB, 16 MB aligned) cleared; CONN-to-AP remap in infracfg (0x380 bits 11:0 =
 * base >> 24; 0x388 bits 27:16 = 0x010 for the peripheral window), as the stock driver at probe.
 * Power-off in reverse; the MCU reset is released after the domain is off (as found at boot).
 * CONNSYS registers are accessed only while the power domain is on (pm_runtime active): an access to a
 * powered-off CONNSYS register would hang the bus.
 * Not done: VCN28 HW mode (PMIC op-mode registers 0x1b8c/0x1b94), the A-die pin driving strength, the
 * MT6357 LDO OC-interrupt unmask (0x18d0) of the stock regulator driver, EMI MPU region (not needed for the
 * MCU boot, W3a), PSM.
 *
 * debugfs b6consys/: "power" (write 1 = on + IDs, 2 = + MCU boot, 3 = + BTIF/WMT bring-up, 0 = off;
 * read = state), "ids" (last result), "wmt" (bring-up result, BTIF interrupt diagnostics), "wifi" (W4: 1 = create
 * the WiFi MAC device from the child node for mt76 after a complete bring-up, 0 = remove), "btif_irq" (write
 * "off" (default)/"low"/"high": BTIF RX interrupt for the next power-on; W3b trial 1: "low" from the DT stormed - the line
 * stayed asserted without RX data, the kernel disabled it after 100000 calls).
 * RX: interrupt, plus polling of LSR data-ready every 1 ms while waiting for an event (works without the interrupt).
 * W3b trial 2: "high" never fired, even with RX data; RX by polling worked (REG_READ x3, PDA config), then no event
 * to RESET after the patch. Debug knobs "btif_tx" (0 = LSR THRE/TEMT as stock, 1 = TEMT + 8 bytes, 2 = TEMT +
 * 1 byte) and "patch_gap_us" (pause per 1000-byte fragment) test whether patch bytes are lost on TX.
 * W3b trial 3: modes 0 and 1 lose bytes (no event to RESET), mode 2 works (patch in 43 ms, stock ~50 ms) and is the
 * default; the sequence then ran to QUERY_STP in full mode, SET_CHIP_ID went out with a repeated seq (fixed).
 * RX by DMA (2026-12-25): the BTIF's AP-DMA channel writes into a ring in memory and interrupts, as stock; if a
 * bring-up receives nothing that way, the next start polls again. Needed for Bluetooth, whose events come unasked.
 * Bluetooth (docs/bluetooth.md): the WMT command FUNC_CTRL switches the function on, HCI packets (H4) travel as
 * STP type 0; b6-consys registers a HCI device (hci0) for them. rfkill switch "b6-consys-bt", blocked at boot.
 */
#include <linux/clk.h>
#include <linux/crc16.h>
#include <linux/debugfs.h>
#include <linux/delay.h>
#include <linux/dma-mapping.h>
#include <linux/firmware.h>
#include <linux/hex.h>
#include <linux/interrupt.h>
#include <linux/irq.h>
#include <linux/io.h>
#include <linux/iopoll.h>
#include <linux/kfifo.h>
#include <linux/mfd/syscon.h>
#include <linux/etherdevice.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/vmalloc.h>
#include <linux/of.h>
#include <linux/of_platform.h>
#include <linux/of_reserved_mem.h>
#include <linux/pinctrl/consumer.h>
#include <linux/platform_device.h>
#include <linux/pm_runtime.h>
#include <linux/regmap.h>
#include <linux/regulator/consumer.h>
#include <linux/rtnetlink.h>
#include <linux/reset.h>
#include <linux/rfkill.h>
#include <linux/timekeeping.h>
#include <linux/suspend.h>
#include <linux/unaligned.h>
#include <linux/wait.h>
#include <linux/workqueue.h>
#include <net/bluetooth/bluetooth.h>
#include <net/bluetooth/hci_core.h>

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

/* MCU patch over BTIF (stock mtk_wcn_soc_patch_dwn + mtk_wcn_soc_pda_patch_dwn) */
#define MCU_PATCH		"soc1_0_patch_mcu_1_1_hdr.bin"
#define MCU_PATCH_HDR_LEN	30		/* struct WMT_PATCH (28) + 2-byte checksum */
#define MCU_PATCH_ADDR		24		/* u32 LE; PDA target = addr & ~0xff */
#define PDA_HDR_LEN		12
#define PDA_FRAG		1000

/* BTIF, PIO mode (stock btif_priv.h) */
#define BTIF_RBR		0x00
#define BTIF_THR		0x00
#define BTIF_IER		0x04
#define BTIF_IIR		0x08		/* read */
#define BTIF_FIFOCTRL		0x08		/* write */
#define BTIF_FAKELCR		0x0c
#define BTIF_LSR		0x14
#define BTIF_DMA_EN		0x4c
#define BTIF_TRI_LVL		0x60
#define BTIF_HANDSHAKE		0x6c
#define BTIF_IER_RXFEN		BIT(0)
#define BTIF_IER_TXEEN		BIT(1)
#define BTIF_IIR_RX		BIT(2)
#define BTIF_IIR_RX_TIMEOUT	(0x11 << 2)
#define BTIF_LSR_DR		BIT(0)
#define BTIF_LSR_THRE		BIT(5)
#define BTIF_LSR_TEMT		BIT(6)
#define BTIF_FIFOCTRL_CLR_RX	BIT(1)
#define BTIF_FIFOCTRL_CLR_TX	BIT(2)
#define BTIF_DMA_EN_RX		BIT(0)
#define BTIF_DMA_EN_TX		BIT(1)
#define BTIF_DMA_EN_AUTORST	BIT(2)
#define BTIF_TRI_LOOP_EN	BIT(7)
#define BTIF_TX_FIFO		16
#define BTIF_TX_THRE		8
#define BTIF_RX_THRE		1
#define BTIF_TRI_LVL_VAL	((BTIF_TX_THRE & 0xf) | ((BTIF_RX_THRE & 0x7) << 4))
#define BTIF_TX_TIMEOUT_US	20000

/* BTIF RX channel of the AP-DMA block (stock btif_dma_priv.h) */
#define RXD_INT_FLAG		0x00		/* write 1 to clear: bit 0 threshold, bit 1 done */
#define RXD_INT_EN		0x04
#define RXD_EN			0x08
#define RXD_RST			0x0c		/* bit 0 warm, bit 1 hard */
#define RXD_STOP		0x10
#define RXD_ADDR		0x1c
#define RXD_LEN			0x24
#define RXD_THRE		0x28
#define RXD_WPT			0x2c		/* bits 15:0 offset, bit 16 toggles at every wrap */
#define RXD_RPT			0x30
#define RXD_ADDR_H		0x54
#define RXD_INT_BITS		(BIT(0) | BIT(1))
#define RXD_PTR_MASK		0xffff
#define RXD_PTR_WRAP		BIT(16)
#define RXD_SIZE		SZ_8K

/* STP */
#define STP_TYPE_BT		0
#define STP_TYPE_WMT		4
#define STP_MAX_PAYLOAD		2048
#define STP_FRAME_MAX		(4 + STP_MAX_PAYLOAD + 2)
#define STP_WINDOW		7		/* unacknowledged frames, as stock */
#define STP_RTO_MS		180		/* as stock, also the retry limit */
#define STP_RETRY_MAX		10
#define EVT_SLOTS		4
#define EVT_MAX			1024

static const char *const rom_patches[] = {
	"soc1_0_ram_mcu_1_1_hdr.bin", "soc1_0_ram_bt_1_1_hdr.bin", "soc1_0_ram_wifi_1_1_hdr.bin",
};

/*
 * CONNSYS users: WiFi (debugfs wifi) and the manual debug control (debugfs power); Bluetooth. The first user
 * powers CONNSYS up with the full start (W3b sequence), the last one powers it off (the lowest-power state).
 */
#define CONSYS_USER_WIFI	BIT(0)
#define CONSYS_USER_DEBUG	BIT(1)
#define CONSYS_USER_BT		BIT(2)
#define FAULT_LEN		320
/* fault record only: SPM power status, CONN power control; infracfg bus protection; TOPRGU software resets */
#define DIAG_SPM		0x10006000
#define DIAG_SPM_PWR_STA	0x180
#define DIAG_SPM_PWR_STA_CONN	BIT(1)
#define DIAG_SPM_PWR_STA_2ND	0x184
#define DIAG_SPM_CONN_PWR_CON	0x32c
#define DIAG_INFRA		0x10001000
#define DIAG_INFRA_PROT		0x220
#define DIAG_INFRA_PROT_STA	0x228
#define DIAG_INFRA_PROT1	0x250
#define DIAG_INFRA_PROT1_STA	0x258
#define DIAG_RGU		0x10007000
#define DIAG_RGU_SWSYSRST	0x18
#define DIAG_SIZE		0x400
/* mt76 MT_CONN_ON_MISC: bit 2 = the WiFi firmware runs; read only while CONNSYS is on */
#define CONN_ON_MISC		0x180c1140
#define CONN_ON_MISC_N9_RDY	BIT(2)
#define CONSYS_OFF_SETTLE_MS	5	/* MT6631 datasheet: AVDD18/AVDD33 power-off settling 2-4 ms */

struct bt_rx {				/* H4 packets out of the STP payloads, rx_work only */
	u8 type, hdr[4];
	int hneed, hlen, left;
	struct sk_buff *skb;
};

struct b6_consys {
	struct device *dev;
	void __iomem *mcu, *misc, *btif;
	struct regulator *vcn18, *vcn28, *vcn33;
	struct reset_control *rst;
	struct clk *btif_clk;
	int btif_irq;
	struct pinctrl *pins;
	struct pinctrl_state *pins_on, *pins_off;
	phys_addr_t emi_base;
	void *emi;
	struct mutex lock;
	int on;
	int tries, boot_tries;
	u32 ip_ver, conf_id, hw_id, fw_id, boot_state;
	struct dentry *dbg;
	/*
	 * Chip ID failures in a row. One is normal (a domain left on by the boot loader: off once, retry); from
	 * the second on it is a fault: found 2026-12-25, every power-on read 0 for two days, the domain stayed
	 * on and every sleep drew ~19 mA. Cause unknown, so the first such state is kept for reading.
	 */
	void __iomem *conn_on;
	void __iomem *spm, *infra, *rgu;	/* read-only, for the fault record */
	unsigned int id_fails, fault_total;
	time64_t fault_time, fault_end;
	char fault[2][FAULT_LEN];	/* state at the second failure in a row; after the power-off that followed */

	/* BTIF + STP */
	bool btif_on;
	DECLARE_KFIFO(rx_fifo, u8, 4096);
	spinlock_t rx_lock;		/* kfifo producer: interrupt and poll */
	unsigned int rx_dropped, rx_polled, irq_none;
	u32 irq_snap[8][3];		/* IIR, LSR, IER of the first interrupts without data */
	int irq_mode;
	bool irq_on;			/* BTIF interrupt requested in this power cycle */
	/* RX by DMA */
	void __iomem *rxd;
	struct clk *dma_clk;
	int dma_irq;
	u8 *ring;
	dma_addr_t ring_dma;
	bool dma_want;			/* debugfs btif_dma, for the next start */
	bool dma_failed;		/* a bring-up received nothing by DMA: polled since */
	bool rx_dma;			/* in use in this power cycle */
	unsigned int dma_irqs, dma_bytes, dma_late;	/* dma_late: data found without an interrupt */
	u32 tx_mode;			/* debugfs btif_tx: 0 LSR THRE/TEMT, 1 TEMT + 8 bytes, 2 TEMT + 1 byte */
	u32 patch_gap_us;		/* debugfs patch_gap_us: pause after each PDA fragment */
	/* W4: WiFi MAC (mt76, child node "mediatek,mt6765-wmac"), created on demand */
	bool wifi_on;
	/* WiFi power through rfkill (type wlan, "b6-consys-wifi"): unblock = CONNSYS start + mt76, block = off */
	struct rfkill *rfk;
	struct work_struct wifi_work;
	bool wifi_block;		/* wanted state, from rfkill (set_block) or debugfs wifi */
	bool wifi_resume;		/* switched off for system sleep: start again after resume */
	struct work_struct rx_work;
	struct mutex tx_lock;		/* BTIF TX; also guards rx_expect for the ack field */
	bool stp_full;			/* full STP (seq/ack/checksum/CRC) after SET_STP */
	u8 tx_seq, rx_expect;		/* tx_seq: seq of the next data frame */
	u8 tx_una;			/* oldest frame without an ack (evt_lock); == tx_seq: none */
	u8 *txb[8];			/* frames by seq, kept until their ack */
	int txl[8];
	struct delayed_work rto_work;
	int tx_retries;
	unsigned int retransmits;
	bool stp_dead;			/* no ack after STP_RETRY_MAX repeats */
	/* parser, rx_work only */
	u8 hdr[4];
	int hlen, plen, got;
	u8 pbuf[STP_MAX_PAYLOAD + 2];
	/* to the waiter */
	spinlock_t evt_lock;
	wait_queue_head_t evt_wait;
	int evt_head, evt_tail;
	int evt_len[EVT_SLOTS];
	u8 evt[EVT_SLOTS][EVT_MAX];
	unsigned int crc_errors, unsolicited;
	/* result */
	int wmt_step, wmt_err;
	u32 wmt_regs[3];
	unsigned long users;		/* CONSYS_USER_* bits: CONNSYS stays powered while any is set */
	ktime_t off_time;		/* last power-off (MT6631 supplies settle in <= 4 ms) */
	u8 *peek;			/* debugfs peek buffer (vmalloc, PEEK_MAX words) */
	u32 peek_len;
	struct notifier_block pm_nb;	/* system suspend refused while CONNSYS is powered */
	u8 adie[4];
	int cal_len;
	/* Bluetooth */
	struct hci_dev *hdev;
	struct mutex bt_rx_lock;	/* hdev against rx_work */
	struct bt_rx btr;
	struct sk_buff_head bt_txq;
	struct workqueue_struct *bt_wq;
	struct work_struct bt_tx_work, bt_work;
	struct rfkill *bt_rfk;
	bool bt_on, bt_block, bt_resume;
	bdaddr_t bdaddr;		/* sysfs bt_address, for the next start */
	unsigned int bt_bad;
	bool wifi_used;			/* mt76 loaded its firmware in this power cycle: not a second time */
};

static void pins(struct b6_consys *c, bool on)
{
	struct pinctrl_state *s = on ? c->pins_on : c->pins_off;

	if (c->pins && !IS_ERR_OR_NULL(s) && pinctrl_select_state(c->pins, s))
		dev_warn(c->dev, "pin state %s failed\n", on ? "on" : "off");
}

/* ---- BTIF ---- */

static irqreturn_t btif_irq(int irq, void *data);

/* ---- BTIF RX by DMA: the channel writes into the ring (WPT), rx_work reads it (RPT) ---- */

static irqreturn_t rxd_irq(int irq, void *data)
{
	struct b6_consys *c = data;

	if (!(readl(c->rxd + RXD_INT_FLAG) & RXD_INT_BITS))
		return IRQ_NONE;
	writel(0, c->rxd + RXD_INT_EN);		/* on again when rx_work has emptied the ring */
	writel(RXD_INT_BITS, c->rxd + RXD_INT_FLAG);
	c->dma_irqs++;
	schedule_work(&c->rx_work);
	return IRQ_HANDLED;
}

static bool rxd_pending(struct b6_consys *c)
{
	return readl(c->rxd + RXD_WPT) != readl(c->rxd + RXD_RPT);
}

/* stock hal_btif_dma_hw_init, RX */
static int rxd_start(struct b6_consys *c)
{
	u32 v;
	int ret;

	ret = clk_prepare_enable(c->dma_clk);
	if (ret)
		return ret;
	writel(BIT(0), c->rxd + RXD_RST);
	if (readl_poll_timeout(c->rxd + RXD_EN, v, !(v & BIT(0)), 100, 1000)) {
		writel(BIT(1), c->rxd + RXD_RST);
		writel(0, c->rxd + RXD_RST);
	}
	writel(lower_32_bits(c->ring_dma), c->rxd + RXD_ADDR);
	writel(upper_32_bits(c->ring_dma), c->rxd + RXD_ADDR_H);
	writel(RXD_SIZE, c->rxd + RXD_LEN);
	writel(0, c->rxd + RXD_WPT);
	writel(0, c->rxd + RXD_RPT);
	writel(1, c->rxd + RXD_THRE);
	writel(RXD_INT_BITS, c->rxd + RXD_INT_FLAG);
	c->dma_irqs = c->dma_bytes = c->dma_late = 0;
	ret = request_irq(c->dma_irq, rxd_irq, 0, "b6-btif-rx", c);
	if (ret) {
		clk_disable_unprepare(c->dma_clk);
		return ret;
	}
	writel(RXD_INT_BITS, c->rxd + RXD_INT_EN);
	writel(BIT(0), c->rxd + RXD_EN);
	return 0;
}

static void rxd_stop(struct b6_consys *c)
{
	u32 v;

	writel(0, c->rxd + RXD_INT_EN);
	free_irq(c->dma_irq, c);
	writel(BIT(0), c->rxd + RXD_STOP);
	if (readl_poll_timeout(c->rxd + RXD_STOP, v, !(v & BIT(0)), 100, 10000))
		dev_warn(c->dev, "BTIF RX DMA does not stop\n");
	clk_disable_unprepare(c->dma_clk);
}

static void btif_set(struct b6_consys *c, u32 reg, u32 bits)
{
	writel(readl(c->btif + reg) | bits, c->btif + reg);
}

static void btif_clr(struct b6_consys *c, u32 reg, u32 bits)
{
	writel(readl(c->btif + reg) & ~bits, c->btif + reg);
}

/* stock hal_btif_hw_init, PIO: normal mode, new handshake, FIFOs cleared, trigger levels, no loopback, no DMA */
static int btif_start(struct b6_consys *c)
{
	int ret;

	ret = clk_prepare_enable(c->btif_clk);
	if (ret)
		return ret;
	kfifo_reset(&c->rx_fifo);
	c->hlen = c->plen = c->got = 0;
	c->stp_full = false;
	c->tx_seq = c->tx_una = 0;
	c->tx_retries = 0;
	c->retransmits = 0;
	c->stp_dead = false;
	c->rx_expect = 0;
	c->evt_head = c->evt_tail = 0;
	c->rx_dropped = c->crc_errors = c->unsolicited = c->rx_polled = c->irq_none = 0;
	memset(c->irq_snap, 0, sizeof(c->irq_snap));
	writel(0, c->btif + BTIF_FAKELCR);
	btif_set(c, BTIF_HANDSHAKE, BIT(0));
	btif_set(c, BTIF_FIFOCTRL, BTIF_FIFOCTRL_CLR_RX);
	btif_clr(c, BTIF_FIFOCTRL, BTIF_FIFOCTRL_CLR_RX);
	btif_set(c, BTIF_FIFOCTRL, BTIF_FIFOCTRL_CLR_TX);
	btif_clr(c, BTIF_FIFOCTRL, BTIF_FIFOCTRL_CLR_TX);
	writel(BTIF_TRI_LVL_VAL, c->btif + BTIF_TRI_LVL);
	btif_clr(c, BTIF_TRI_LVL, BTIF_TRI_LOOP_EN);
	btif_clr(c, BTIF_DMA_EN, BTIF_DMA_EN_TX | BTIF_DMA_EN_RX);
	btif_set(c, BTIF_DMA_EN, BTIF_DMA_EN_AUTORST);
	btif_clr(c, BTIF_IER, BTIF_IER_TXEEN);
	/*
	 * RX is polled. The PIO RX interrupt is off by default: "low" (DT) stays asserted without data and the kernel
	 * disables it after 100000 calls on every start ("nobody cared", W3b, W4b boot test); "high" never fires.
	 * debugfs btif_irq turns it on for diagnostics; requested per start, which also clears an earlier disable.
	 */
	if (c->irq_mode) {
		btif_set(c, BTIF_IER, BTIF_IER_RXFEN);
		ret = request_irq(c->btif_irq, btif_irq,
				  c->irq_mode == 2 ? IRQF_TRIGGER_HIGH : IRQF_TRIGGER_LOW, "b6-btif", c);
		if (ret) {
			btif_clr(c, BTIF_IER, BTIF_IER_RXFEN);
			clk_disable_unprepare(c->btif_clk);
			return ret;
		}
	} else {
		btif_clr(c, BTIF_IER, BTIF_IER_RXFEN);
	}
	c->irq_on = c->irq_mode != 0;
	c->rx_dma = false;
	if (c->ring && c->dma_want && !c->dma_failed && !c->irq_mode) {
		ret = rxd_start(c);
		if (ret) {
			dev_warn(c->dev, "BTIF RX DMA: %d, polled\n", ret);
		} else {
			c->rx_dma = true;
			btif_set(c, BTIF_DMA_EN, BTIF_DMA_EN_RX);
		}
	}
	c->btif_on = true;
	return 0;
}

static void btif_stop(struct b6_consys *c)
{
	if (!c->btif_on)
		return;
	if (c->irq_on)
		free_irq(c->btif_irq, c);
	c->irq_on = false;
	if (c->rx_dma) {
		btif_clr(c, BTIF_DMA_EN, BTIF_DMA_EN_RX);
		rxd_stop(c);
	}
	cancel_work_sync(&c->rx_work);
	cancel_delayed_work_sync(&c->rto_work);
	c->rx_dma = false;
	btif_clr(c, BTIF_IER, BTIF_IER_RXFEN | BTIF_IER_TXEEN);
	clk_disable_unprepare(c->btif_clk);
	c->btif_on = false;
}

/* polled PIO TX (stock hal_btif_send_data without the TX interrupt); caller holds tx_lock */
static int btif_tx(struct b6_consys *c, const u8 *p, int len)
{
	u32 lsr;
	int n, ret;

	u32 ready = c->tx_mode ? BTIF_LSR_TEMT : BTIF_LSR_TEMT | BTIF_LSR_THRE;

	while (len > 0) {
		ret = readl_poll_timeout_atomic(c->btif + BTIF_LSR, lsr, lsr & ready, 1, BTIF_TX_TIMEOUT_US);
		if (ret) {
			dev_err(c->dev, "BTIF TX stuck (LSR 0x%x, %d bytes left)\n", lsr, len);
			return ret;
		}
		if (c->tx_mode == 2)
			n = 1;
		else if (c->tx_mode == 1)
			n = min(len, BTIF_TX_FIFO - BTIF_TX_THRE);
		else
			n = min(len, (lsr & BTIF_LSR_TEMT) ? BTIF_TX_FIFO : BTIF_TX_FIFO - BTIF_TX_THRE);
		len -= n;
		while (n--)
			writeb(*p++, c->btif + BTIF_THR);
	}
	return 0;
}

static irqreturn_t btif_irq(int irq, void *data)
{
	struct b6_consys *c = data;
	unsigned int n = 0, k;
	u8 b;

	spin_lock(&c->rx_lock);
	while ((readl(c->btif + BTIF_IIR) & (BTIF_IIR_RX | BTIF_IIR_RX_TIMEOUT)) && n < 4096) {
		b = readb(c->btif + BTIF_RBR);
		if (!kfifo_put(&c->rx_fifo, b))
			c->rx_dropped++;
		n++;
	}
	if (!n) {
		k = c->irq_none++;
		if (k < ARRAY_SIZE(c->irq_snap)) {
			c->irq_snap[k][0] = readl(c->btif + BTIF_IIR);
			c->irq_snap[k][1] = readl(c->btif + BTIF_LSR);
			c->irq_snap[k][2] = readl(c->btif + BTIF_IER);
		}
	}
	spin_unlock(&c->rx_lock);
	if (!n)
		return IRQ_NONE;
	schedule_work(&c->rx_work);
	return IRQ_HANDLED;
}

/* RX by polling (LSR data ready), used while waiting for an event: works without the interrupt */
static void btif_poll(struct b6_consys *c)
{
	unsigned long flags;
	unsigned int n = 0;
	u8 b;

	if (c->rx_dma) {			/* the interrupt does it; look all the same, a lost one costs 1 ms */
		if (rxd_pending(c) && schedule_work(&c->rx_work))
			c->dma_late++;
		return;
	}
	spin_lock_irqsave(&c->rx_lock, flags);
	while ((readl(c->btif + BTIF_LSR) & BTIF_LSR_DR) && n < 4096) {
		b = readb(c->btif + BTIF_RBR);
		if (!kfifo_put(&c->rx_fifo, b))
			c->rx_dropped++;
		n++;
	}
	c->rx_polled += n;
	spin_unlock_irqrestore(&c->rx_lock, flags);
	if (n)
		schedule_work(&c->rx_work);
}

/* ---- STP ---- */

static int stp_send_ack(struct b6_consys *c, u8 ack)
{
	u8 f[4] = { 0x80 | ack, 0, 0, 0 };

	f[3] = f[0];
	return btif_tx(c, f, 4);
}

static void stp_deliver(struct b6_consys *c, const u8 *p, int len)
{
	unsigned long flags;
	int next;

	spin_lock_irqsave(&c->evt_lock, flags);
	next = (c->evt_head + 1) % EVT_SLOTS;
	if (next != c->evt_tail) {
		len = min(len, EVT_MAX);
		memcpy(c->evt[c->evt_head], p, len);
		c->evt_len[c->evt_head] = len;
		c->evt_head = next;
	}
	spin_unlock_irqrestore(&c->evt_lock, flags);
	wake_up(&c->evt_wait);
}

/* frames without an ack; caller holds evt_lock (or accepts a value that is just changing) */
static int stp_inflight(struct b6_consys *c)
{
	return (READ_ONCE(c->tx_seq) - READ_ONCE(c->tx_una)) & 7;
}

/* ack = seq of the last frame the chip took: it acknowledges all frames up to this one */
static void stp_ack_seen(struct b6_consys *c, u8 ack)
{
	unsigned long flags;
	bool news = false;

	spin_lock_irqsave(&c->evt_lock, flags);
	if (((ack - c->tx_una) & 7) < stp_inflight(c)) {
		c->tx_una = (ack + 1) & 7;
		c->tx_retries = 0;
		news = true;
	}
	if (news && c->rx_dma) {
		if (stp_inflight(c))
			mod_delayed_work(system_percpu_wq, &c->rto_work, msecs_to_jiffies(STP_RTO_MS));
		else
			cancel_delayed_work(&c->rto_work);
	}
	spin_unlock_irqrestore(&c->evt_lock, flags);
	if (news)
		wake_up(&c->evt_wait);
}

static void bt_rx(struct b6_consys *c, const u8 *p, int len);

/* one complete frame: header c->hdr, payload + 2 CRC bytes in c->pbuf */
static void stp_frame(struct b6_consys *c)
{
	int len = c->plen, type = (c->hdr[1] >> 4) & 7;
	u8 seq = (c->hdr[0] >> 3) & 7;

	if (!c->stp_full) {
		if (type == STP_TYPE_WMT)
			stp_deliver(c, c->pbuf, len);
		return;
	}
	stp_ack_seen(c, c->hdr[0] & 7);
	if (!len)
		return;
	if (crc16(0, c->pbuf, len) != get_unaligned_le16(c->pbuf + len)) {
		c->crc_errors++;
		return;			/* no ack: the chip retransmits */
	}
	mutex_lock(&c->tx_lock);
	if (seq == c->rx_expect) {
		c->rx_expect = (seq + 1) & 7;
		stp_send_ack(c, seq);
		mutex_unlock(&c->tx_lock);
		if (type == STP_TYPE_WMT)
			stp_deliver(c, c->pbuf, len);
		else if (type == STP_TYPE_BT)
			bt_rx(c, c->pbuf, len);
		return;
	}
	stp_send_ack(c, (c->rx_expect - 1) & 7);	/* duplicate */
	mutex_unlock(&c->tx_lock);
}

/* one received byte into the frame parser */
static void stp_rx_byte(struct b6_consys *c, u8 b)
{
	if (c->hlen < 4) {
		if (!c->hlen && (b & 0xc0) != 0x80)
			return;				/* not a frame start */
		c->hdr[c->hlen++] = b;
		if (c->hlen < 4)
			return;
		if (c->stp_full && ((c->hdr[0] + c->hdr[1] + c->hdr[2]) & 0xff) != c->hdr[3]) {
			/* resync: drop the first byte, rescan the other three */
			memmove(c->hdr, c->hdr + 1, 3);
			c->hlen = 3;
			while (c->hlen && (c->hdr[0] & 0xc0) != 0x80) {
				memmove(c->hdr, c->hdr + 1, 2);
				c->hlen--;
			}
			return;
		}
		c->plen = ((c->hdr[1] & 0x0f) << 8) | c->hdr[2];
		c->got = 0;
		if (c->plen > STP_MAX_PAYLOAD) {
			c->hlen = 0;
			return;
		}
		if (c->stp_full && !c->plen) {		/* ack-only frame, no CRC */
			stp_frame(c);
			c->hlen = 0;
		}
		return;
	}
	c->pbuf[c->got++] = b;
	if (c->got == c->plen + 2) {
		stp_frame(c);
		c->hlen = 0;
	}
}

/* the ring from RPT to WPT; the chip is held back by the BTIF handshake while it is full */
static void rxd_drain(struct b6_consys *c)
{
	u32 w, rd, n, i;

	for (;;) {
		w = readl(c->rxd + RXD_WPT);
		rd = readl(c->rxd + RXD_RPT);
		if (w == rd) {
			writel(RXD_INT_BITS, c->rxd + RXD_INT_EN);
			if (!rxd_pending(c))
				return;
			writel(0, c->rxd + RXD_INT_EN);
			continue;
		}
		dma_rmb();
		n = (w & RXD_PTR_MASK) - (rd & RXD_PTR_MASK);
		if ((w ^ rd) & RXD_PTR_WRAP)
			n += RXD_SIZE;
		if (n > RXD_SIZE) {
			dev_err_ratelimited(c->dev, "BTIF RX DMA pointers 0x%x 0x%x\n", w, rd);
			n = 0;
		}
		for (i = 0; i < n; i++)
			stp_rx_byte(c, c->ring[((rd & RXD_PTR_MASK) + i) % RXD_SIZE]);
		c->dma_bytes += n;
		writel(w, c->rxd + RXD_RPT);
	}
}

static void stp_rx_work(struct work_struct *w)
{
	struct b6_consys *c = container_of(w, struct b6_consys, rx_work);
	u8 b;

	if (c->rx_dma)
		rxd_drain(c);
	while (kfifo_get(&c->rx_fifo, &b))
		stp_rx_byte(c, b);
}

/* takes tx_lock with a free place in the window; the lock is not held while waiting (rx_work needs it for acks) */
static int stp_lock_window(struct b6_consys *c)
{
	unsigned long end = jiffies + msecs_to_jiffies(3000);

	for (;;) {
		mutex_lock(&c->tx_lock);
		if (!c->stp_full || stp_inflight(c) < STP_WINDOW)
			return 0;
		mutex_unlock(&c->tx_lock);
		if (c->stp_dead)
			return -EIO;
		if (time_after(jiffies, end))
			return -ETIMEDOUT;
		if (!wait_event_timeout(c->evt_wait, stp_inflight(c) < STP_WINDOW || c->stp_dead,
					msecs_to_jiffies(c->rx_dma ? 100 : 1)))
			btif_poll(c);
	}
}

/* send one frame in the current STP mode; caller holds no lock */
static int stp_send(struct b6_consys *c, int type, const u8 *p, int len)
{
	unsigned long flags;
	u8 *h, seq;
	int ret;

	if (len > STP_MAX_PAYLOAD)
		return -EMSGSIZE;
	ret = stp_lock_window(c);
	if (ret)
		return ret;
	seq = c->tx_seq;
	h = c->txb[seq];
	h[0] = c->stp_full ? 0x80 | (c->tx_seq << 3) | ((c->rx_expect - 1) & 7) : 0x80;
	h[1] = (type << 4) | ((len >> 8) & 0x0f);
	h[2] = len & 0xff;
	h[3] = c->stp_full ? (h[0] + h[1] + h[2]) & 0xff : 0;
	memcpy(h + 4, p, len);
	put_unaligned_le16(c->stp_full ? crc16(0, p, len) : 0, h + 4 + len);
	c->txl[seq] = 4 + len + 2;
	if (c->stp_full) {
		spin_lock_irqsave(&c->evt_lock, flags);
		c->tx_seq = (seq + 1) & 7;
		if (c->rx_dma)
			mod_delayed_work(system_percpu_wq, &c->rto_work, msecs_to_jiffies(STP_RTO_MS));
		spin_unlock_irqrestore(&c->evt_lock, flags);
	}
	ret = btif_tx(c, h, c->txl[seq]);
	mutex_unlock(&c->tx_lock);
	return ret;
}

/* no ack in time: resync bytes, then every frame without an ack again (stock stp_do_tx_timeout) */
static void stp_rto_work(struct work_struct *w)
{
	struct b6_consys *c = container_of(to_delayed_work(w), struct b6_consys, rto_work);
	static const u8 resync[4] = { 0x7f, 0x7f, 0x7f, 0x7f };
	unsigned long flags;
	int n, seq;

	mutex_lock(&c->tx_lock);
	spin_lock_irqsave(&c->evt_lock, flags);
	seq = c->tx_una;
	n = stp_inflight(c);
	spin_unlock_irqrestore(&c->evt_lock, flags);
	if (!n || !c->stp_full || c->stp_dead)
		goto out;
	if (++c->tx_retries > STP_RETRY_MAX) {
		c->stp_dead = true;
		dev_err(c->dev, "STP: no ack after %d repeats, %d frames open\n", STP_RETRY_MAX, n);
		wake_up(&c->evt_wait);
		if (c->bt_on)
			queue_work(system_long_wq, &c->bt_work);
		goto out;
	}
	c->retransmits++;
	btif_tx(c, resync, sizeof(resync));
	for (; n--; seq = (seq + 1) & 7)
		btif_tx(c, c->txb[seq], c->txl[seq]);
	mod_delayed_work(system_percpu_wq, &c->rto_work, msecs_to_jiffies(STP_RTO_MS));
out:
	mutex_unlock(&c->tx_lock);
}

static bool evt_pending(struct b6_consys *c)
{
	unsigned long flags;
	bool r;

	spin_lock_irqsave(&c->evt_lock, flags);
	r = c->evt_head != c->evt_tail;
	spin_unlock_irqrestore(&c->evt_lock, flags);
	return r;
}

/* wait for the event of opcode op; returns its length (copied to out) or a negative error */
static int wmt_wait(struct b6_consys *c, u8 op, u8 *out, int max, int tmo_ms)
{
	unsigned long end = jiffies + msecs_to_jiffies(tmo_ms), flags;
	int len;

	for (;;) {
		while (!wait_event_timeout(c->evt_wait, evt_pending(c), msecs_to_jiffies(1))) {
			if (time_after(jiffies, end))
				return -ETIMEDOUT;
			btif_poll(c);
		}
		spin_lock_irqsave(&c->evt_lock, flags);
		len = min(c->evt_len[c->evt_tail], max);
		memcpy(out, c->evt[c->evt_tail], len);
		c->evt_tail = (c->evt_tail + 1) % EVT_SLOTS;
		spin_unlock_irqrestore(&c->evt_lock, flags);
		if (len >= 4 && out[0] == 0x02 && out[1] == op)
			return len;
		c->unsolicited++;
		dev_info(c->dev, "WMT: other event %*ph\n", min(len, 16), out);
		if (time_after(jiffies, end))
			return -ETIMEDOUT;
	}
}

/* command + matching event; status byte (event[4]) must be 0 unless any_status */
static int wmt_cmd(struct b6_consys *c, const char *name, const u8 *cmd, int len, u8 *evt, int max, int tmo_ms,
		   bool any_status)
{
	int ret;

	ret = stp_send(c, STP_TYPE_WMT, cmd, len);
	if (ret)
		return ret;
	ret = wmt_wait(c, cmd[1], evt, max, tmo_ms);
	if (ret < 0) {
		dev_err(c->dev, "WMT %s: no event (%d), %d frames without ack\n", name, ret, stp_inflight(c));
		return ret;
	}
	dev_info(c->dev, "WMT %s: %*ph%s\n", name, min(ret, 16), evt, ret > 16 ? " ..." : "");
	if (!any_status && (ret < 5 || evt[4])) {
		dev_err(c->dev, "WMT %s: status %d\n", name, ret < 5 ? -1 : evt[4]);
		return -EIO;
	}
	return ret;
}

#define WMT(name, tmo, ...) do {						\
		static const u8 _cmd[] = { __VA_ARGS__ };			\
		ret = wmt_cmd(c, name, _cmd, sizeof(_cmd), evt, EVT_MAX, tmo, false); \
		if (ret < 0)							\
			goto out;						\
		c->wmt_step++;							\
	} while (0)

/* MCU patch: PDA config command, then 12-byte PDA header and the patch body as raw BTIF data */
static int wmt_patch(struct b6_consys *c, u8 *evt)
{
	u8 cfg[21] = { 0x01, 0x01, 0x11, 0x00, 0x00, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x2f, 0x02, 0x02, 0x00 };
	u8 pda[PDA_HDR_LEN] = { };
	const struct firmware *fw;
	const u8 *body;
	ktime_t t0;
	u32 addr, size, off, n;
	int ret;

	ret = request_firmware(&fw, MCU_PATCH, c->dev);
	if (ret)
		return ret;
	if (fw->size <= MCU_PATCH_HDR_LEN || memcmp(fw->data + 16, "ALPS", 4)) {
		ret = -EINVAL;
		goto out;
	}
	addr = get_unaligned_le32(fw->data + MCU_PATCH_ADDR) & ~0xffu;
	body = fw->data + MCU_PATCH_HDR_LEN;
	size = fw->size - MCU_PATCH_HDR_LEN;
	put_unaligned_le32(addr, cfg + 5);
	put_unaligned_le32(size, cfg + 9);
	ret = wmt_cmd(c, "PATCH PDA config", cfg, sizeof(cfg), evt, EVT_MAX, 1000, false);
	if (ret < 0)
		goto out;
	put_unaligned_le32(size + PDA_HDR_LEN, pda);
	t0 = ktime_get();
	mutex_lock(&c->tx_lock);
	ret = btif_tx(c, pda, PDA_HDR_LEN);
	for (off = 0; !ret && off < size; off += n) {
		n = min_t(u32, size - off, PDA_FRAG);
		ret = btif_tx(c, body + off, n);
		if (c->patch_gap_us)
			usleep_range(c->patch_gap_us, c->patch_gap_us + 100);
	}
	mutex_unlock(&c->tx_lock);
	dev_info(c->dev, "WMT patch %s: %u bytes to 0x%x (built %.15s) in %lld us, btif_tx %u, gap %u us: %d\n",
		 MCU_PATCH, size, addr, fw->data, ktime_us_delta(ktime_get(), t0), c->tx_mode, c->patch_gap_us, ret);
out:
	release_firmware(fw);
	return ret;
}

static int wmt_time(struct b6_consys *c, u8 *evt)
{
	u8 cmd[13] = { 0x01, 0xf0, 0x09, 0x00, 0x02 };
	struct timespec64 ts;

	ktime_get_real_ts64(&ts);
	put_unaligned_le32((u32)ts.tv_sec, cmd + 5);
	put_unaligned_le32(ts.tv_nsec / NSEC_PER_USEC, cmd + 9);
	return wmt_cmd(c, "time", cmd, sizeof(cmd), evt, EVT_MAX, 1000, true);
}

/* the stock cold-start sequence (docs/wifi-mainline.md W2), without PSM */
static int wmt_bringup(struct b6_consys *c)
{
	static const u32 regs[3] = { 0x80000008, 0x80000000, 0x80000004 };
	u8 cmd[20] = { 0x01, 0x08, 0x10, 0x00, 0x02, 0x01, 0x00, 0x01, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff, 0, 0 };
	u8 *evt;
	int ret, i;

	evt = kmalloc(EVT_MAX, GFP_KERNEL);
	if (!evt)
		return -ENOMEM;
	c->wmt_step = 0;
	for (i = 0; i < 3; i++) {
		put_unaligned_le32(regs[i], cmd + 8);
		ret = wmt_cmd(c, "REG_READ", cmd, sizeof(cmd), evt, EVT_MAX, 1000, false);
		if (ret < 0)
			goto out;
		c->wmt_regs[i] = ret >= 16 ? get_unaligned_le32(evt + 12) : 0;
		c->wmt_step++;
	}
	ret = wmt_patch(c, evt);
	if (ret < 0)
		goto out;
	c->wmt_step++;
	WMT("RESET", 1000, 0x01, 0x07, 0x01, 0x00, 0x04);
	WMT("QUERY_STP", 1000, 0x01, 0x04, 0x01, 0x00, 0x04);
	WMT("SET_STP", 1000, 0x01, 0x04, 0x05, 0x00, 0x03, 0xdb, 0x0e, 0x68, 0x01);
	c->stp_full = true;
	msleep(10);		/* the chip changes its mode (stock: 10 ms, at least 2 needed; without it a frame got lost) */
	WMT("QUERY_STP full", 1000, 0x01, 0x04, 0x01, 0x00, 0x04);
	WMT("SET_CHIP_ID", 1000, 0x01, 0x02, 0x05, 0x00, 0x11, 0x65, 0x67, 0x00, 0x00);
	WMT("QUERY_A_DIE", 1000, 0x01, 0x02, 0x01, 0x00, 0x12);
	memcpy(c->adie, evt + 5, 4);
	WMT("COEX 0x15", 1000, 0x01, 0x10, 0x02, 0x00, 0x15, 0x01);
	WMT("CONFIG 0x10", 1000, 0x01, 0x02, 0x04, 0x00, 0x10, 0x03, 0xc0, 0x0e);
	WMT("RF cal start", 5000, 0x01, 0x14, 0x01, 0x00, 0x01);
	c->cal_len = ret;
	WMT("RF cal get", 2000, 0x01, 0x14, 0x01, 0x00, 0x03);
	WMT("COEX 0x1e", 1000, 0x01, 0x10, 0x04, 0x00, 0x1e, 0x00, 0x00, 0x00);
	WMT("COEX 0x1f", 1000, 0x01, 0x10, 0x04, 0x00, 0x1f, 0x00, 0x00, 0x00);
	WMT("COEX 0x20", 1000, 0x01, 0x10, 0x04, 0x00, 0x20, 0x00, 0x00, 0x00);
	WMT("STRAP", 1000, 0x01, 0x05, 0x02, 0x00, 0x02, 0x02);
	ret = wmt_time(c, evt);
	if (ret < 0)
		goto out;
	c->wmt_step++;
	{
		static const u8 f003[] = { 0x01, 0xf0, 0x02, 0x00, 0x03, 0x00 };

		ret = wmt_cmd(c, "0xf0 03", f003, sizeof(f003), evt, EVT_MAX, 1000, true);
		if (ret < 0)
			goto out;
		c->wmt_step++;
	}
	ret = wmt_time(c, evt);
	if (ret < 0)
		goto out;
	c->wmt_step++;
	ret = 0;
out:
	c->wmt_err = ret < 0 ? ret : 0;
	dev_info(c->dev, "WMT bring-up: %d steps, result %d (crc errors %u, other events %u, rx dropped %u, polled %u, "
		 "irq without data %u, first IIR/LSR/IER 0x%x/0x%x/0x%x)\n", c->wmt_step, c->wmt_err, c->crc_errors,
		 c->unsolicited, c->rx_dropped, c->rx_polled, c->irq_none, c->irq_snap[0][0], c->irq_snap[0][1],
		 c->irq_snap[0][2]);
	kfree(evt);
	return c->wmt_err;
}

/* ---- power ---- */

/*
 * Keep wlan0's MAC across a WiFi off/on (system sleep, rfkill): the chip has no NVRAM, so mt76 takes the address
 * from the DT node ("local-mac-address") or picks a random one. Before the device goes, the address user space
 * gave the interface (b6-wifi: the fixed MAC) is stored in the node; the next mt76 probe starts with it. Without
 * this a sleep brought wlan0 back with a random MAC and a new DHCP address (2026-12-13). Updated only on a
 * change: of_update_property() keeps the old property (dead list).
 */
static void wifi_keep_mac(struct b6_consys *c)
{
	struct device_node *np = of_get_compatible_child(c->dev->of_node, "mediatek,mt6765-wmac");
	struct platform_device *pdev;
	struct net_device *nd;
	struct property *prop;
	u8 mac[ETH_ALEN];
	bool found = false;
	const void *old;
	int len;

	if (!np)
		return;
	pdev = of_find_device_by_node(np);
	if (pdev) {
		rtnl_lock();
		for_each_netdev(&init_net, nd) {
			if (nd->dev.parent == &pdev->dev && is_valid_ether_addr(nd->dev_addr)) {
				ether_addr_copy(mac, nd->dev_addr);
				found = true;
				break;
			}
		}
		rtnl_unlock();
		put_device(&pdev->dev);
	}
	old = of_get_property(np, "local-mac-address", &len);
	if (found && !(old && len == ETH_ALEN && !memcmp(old, mac, ETH_ALEN))) {
		prop = kzalloc(sizeof(*prop) + ETH_ALEN, GFP_KERNEL);
		if (prop) {
			prop->name = "local-mac-address";
			prop->length = ETH_ALEN;
			prop->value = prop + 1;
			memcpy(prop->value, mac, ETH_ALEN);
			if (of_update_property(np, prop))
				kfree(prop);
			else
				dev_info(c->dev, "WiFi MAC kept for the next start\n");
		}
	}
	of_node_put(np);
}

static void wifi_off(struct b6_consys *c)
{
	if (!c->wifi_on)
		return;
	wifi_keep_mac(c);
	of_platform_depopulate(c->dev);		/* mt76 remove: firmware stop, DMA off */
	c->wifi_on = false;
	dev_info(c->dev, "WiFi device removed\n");
}

/* W4: create the WiFi MAC device (child node) after a successful bring-up; mt76 probes it */
static int wifi_on(struct b6_consys *c)
{
	struct device_node *np;
	int ret;

	if (c->wifi_on)
		return -EBUSY;
	if (c->on != 3 || c->wmt_err || c->wmt_step < 21)
		return -ENODEV;
	np = of_get_compatible_child(c->dev->of_node, "mediatek,mt6765-wmac");
	if (!np)
		return -ENODEV;
	of_node_put(np);
	/*
	 * Trigger type from the DT only (level low as stock; W4a trial 2: works). A runtime override made the
	 * next populate fail: the DT lookup then sees a type mismatch and maps no IRQ ("IRQ index 0 not found").
	 */
	ret = of_platform_populate(c->dev->of_node, NULL, NULL, c->dev);
	if (ret)
		return ret;
	c->wifi_on = true;
	c->wifi_used = true;
	dev_info(c->dev, "WiFi device created\n");
	return 0;
}

/* ---- Bluetooth: HCI device over STP type 0 ---- */

/* WMT FUNC_CTRL, driver type 0 = Bluetooth (stock wmt_core_func_ctrl_cmd); its 3.3 V supply is VCN33, on already */
static int bt_func(struct b6_consys *c, bool on)
{
	const u8 cmd[6] = { 0x01, 0x06, 0x02, 0x00, 0x00, on };
	u8 evt[16];
	int ret;

	ret = wmt_cmd(c, on ? "BT on" : "BT off", cmd, sizeof(cmd), evt, sizeof(evt), 2000, false);
	return ret < 0 ? ret : 0;
}

/*
 * The chip reports the connectionless broadcast features (extended features, page 2, bits 0-3) but answers "unknown
 * command" to READ_SYNC_TRAIN_PARAMS (reader, 2026-12-25); the HCI core then gives up the start. Not reported.
 */
static void bt_fix_features(struct sk_buff *skb)
{
	struct hci_rp_read_local_ext_features *rp;
	struct hci_rp_read_local_commands *rc;
	struct hci_ev_cmd_complete *cc;
	void *reply;
	int len = skb->len - HCI_EVENT_HDR_SIZE - (int)sizeof(*cc);

	if (len < 1 || skb->data[0] != HCI_EV_CMD_COMPLETE)
		return;
	cc = (void *)(skb->data + HCI_EVENT_HDR_SIZE);
	reply = cc + 1;
	switch (le16_to_cpu(cc->opcode)) {
	case HCI_OP_READ_LOCAL_EXT_FEATURES:
		rp = reply;
		if (len >= sizeof(*rp) && !rp->status && rp->page == 2)
			rp->features[0] &= ~(LMP_CPB_CENTRAL | LMP_CPB_PERIPHERAL | LMP_SYNC_TRAIN | LMP_SYNC_SCAN);
		break;
	case HCI_OP_READ_LOCAL_COMMANDS:
		/*
		 * The chip leaves out the LE commands of Bluetooth 4.0 (octets 25-28 are 0) but has them. Linux
		 * takes the LE event mask from this list: without "remote features complete" every LE connection
		 * waited for that event and no data was sent (2026-12-26).
		 */
		rc = reply;
		if (len >= sizeof(*rc) && !rc->status) {
			rc->commands[25] |= 0xf7;
			rc->commands[26] |= 0xff;
			rc->commands[27] |= 0xff;
			rc->commands[28] |= 0x7f;
		}
		break;
	}
}

/* H4 stream out of the STP payloads: a packet may span frames, a frame may hold several packets */
static void bt_rx(struct b6_consys *c, const u8 *p, int len)
{
	struct bt_rx *b = &c->btr;
	int n;

	mutex_lock(&c->bt_rx_lock);
	if (!c->hdev)
		goto out;
	c->hdev->stat.byte_rx += len;
	while (len) {
		if (!b->hneed) {
			b->type = *p++;
			len--;
			b->hneed = b->type == HCI_EVENT_PKT ? HCI_EVENT_HDR_SIZE :
				   b->type == HCI_ACLDATA_PKT ? HCI_ACL_HDR_SIZE :
				   b->type == HCI_SCODATA_PKT ? HCI_SCO_HDR_SIZE : 0;
			b->hlen = 0;
			if (!b->hneed) {
				c->bt_bad++;		/* not H4: nothing more to find in this frame */
				break;
			}
			continue;
		}
		if (!b->skb) {
			b->hdr[b->hlen++] = *p++;
			len--;
			if (b->hlen < b->hneed)
				continue;
			b->left = b->type == HCI_EVENT_PKT ? b->hdr[1] :
				  b->type == HCI_SCODATA_PKT ? b->hdr[2] : get_unaligned_le16(b->hdr + 2);
			b->skb = b->left <= HCI_MAX_FRAME_SIZE ? bt_skb_alloc(b->hneed + b->left, GFP_KERNEL) : NULL;
			if (!b->skb) {
				c->bt_bad++;
				b->hneed = 0;
				break;
			}
			skb_put_data(b->skb, b->hdr, b->hneed);
		} else {
			n = min(len, b->left);
			skb_put_data(b->skb, p, n);
			p += n;
			len -= n;
			b->left -= n;
		}
		if (!b->left) {
			if (b->type == HCI_EVENT_PKT)
				bt_fix_features(b->skb);
			hci_skb_pkt_type(b->skb) = b->type;
			hci_recv_frame(c->hdev, b->skb);	/* takes the skb in every case */
			b->skb = NULL;
			b->hneed = 0;
		}
	}
out:
	mutex_unlock(&c->bt_rx_lock);
}

static void bt_tx_work_fn(struct work_struct *w)
{
	struct b6_consys *c = container_of(w, struct b6_consys, bt_tx_work);
	struct hci_dev *hdev = c->hdev;
	struct sk_buff *skb;

	while ((skb = skb_dequeue(&c->bt_txq))) {
		if (stp_send(c, STP_TYPE_BT, skb->data, skb->len))
			hdev->stat.err_tx++;
		else
			hdev->stat.byte_tx += skb->len;
		kfree_skb(skb);
	}
}

static int bt_open(struct hci_dev *hdev)
{
	return 0;
}

static int bt_flush(struct hci_dev *hdev)
{
	struct b6_consys *c = hci_get_drvdata(hdev);

	skb_queue_purge(&c->bt_txq);
	return 0;
}

static int bt_close(struct hci_dev *hdev)
{
	struct b6_consys *c = hci_get_drvdata(hdev);

	skb_queue_purge(&c->bt_txq);
	cancel_work_sync(&c->bt_tx_work);
	return 0;
}

static int bt_send(struct hci_dev *hdev, struct sk_buff *skb)
{
	struct b6_consys *c = hci_get_drvdata(hdev);

	if (c->stp_dead)
		return -EIO;
	switch (hci_skb_pkt_type(skb)) {
	case HCI_COMMAND_PKT:
		hdev->stat.cmd_tx++;
		break;
	case HCI_ACLDATA_PKT:
		hdev->stat.acl_tx++;
		break;
	case HCI_SCODATA_PKT:
		hdev->stat.sco_tx++;
		break;
	default:
		return -EILSEQ;
	}
	*(u8 *)skb_push(skb, 1) = hci_skb_pkt_type(skb);
	skb_queue_tail(&c->bt_txq, skb);
	queue_work(c->bt_wq, &c->bt_tx_work);
	return 0;
}

static int bt_vendor(struct hci_dev *hdev, u16 op, const void *p, u8 len)
{
	struct sk_buff *skb = __hci_cmd_sync(hdev, op, len, p, HCI_INIT_TIMEOUT);
	int ret = 0;

	if (IS_ERR(skb))
		ret = PTR_ERR(skb);
	else if (skb->len && skb->data[0])
		ret = -EIO;
	if (ret)
		bt_dev_warn(hdev, "vendor command 0x%04x: %d", op, ret);
	if (!IS_ERR(skb))
		kfree_skb(skb);
	return ret;
}

static int bt_set_bdaddr(struct hci_dev *hdev, const bdaddr_t *a)
{
	return bt_vendor(hdev, 0xfc1a, a, sizeof(*a));
}

/* the stock library's start sequence for this chip; the values are the ones in the B6's settings partition */
static int bt_setup_dev(struct hci_dev *hdev)
{
	static const u8 radio[] = { 0x07, 0x00, 0x00, 0x00, 0x05, 0x07 };
	static const u8 tx_offset[] = { 0xff, 0xff, 0xff };
	static const u8 sleep[] = { 0x03, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00 };
	struct b6_consys *c = hci_get_drvdata(hdev);
	int ret;

	if (bacmp(&c->bdaddr, BDADDR_ANY)) {
		ret = bt_set_bdaddr(hdev, &c->bdaddr);
		if (ret)
			return ret;
	}
	bt_vendor(hdev, 0xfc79, radio, sizeof(radio));
	bt_vendor(hdev, 0xfc93, tx_offset, sizeof(tx_offset));
	bt_vendor(hdev, 0xfc7a, sleep, sizeof(sleep));
	return 0;
}

static void bt_off(struct b6_consys *c)
{
	struct hci_dev *hdev = c->hdev;

	if (!c->bt_on)
		return;
	c->bt_on = false;
	hci_unregister_dev(hdev);
	mutex_lock(&c->bt_rx_lock);
	c->hdev = NULL;
	kfree_skb(c->btr.skb);
	memset(&c->btr, 0, sizeof(c->btr));
	mutex_unlock(&c->bt_rx_lock);
	hci_free_dev(hdev);
	if (!c->stp_dead)
		bt_func(c, false);
	dev_info(c->dev, "Bluetooth device removed\n");
}

/* CONNSYS is up (consys_get) */
static int bt_on(struct b6_consys *c)
{
	struct hci_dev *hdev;
	int ret;

	if (!c->rx_dma || c->stp_dead)
		return -ENODEV;
	hdev = hci_alloc_dev();
	if (!hdev)
		return -ENOMEM;
	hdev->bus = HCI_UART;
	hdev->manufacturer = 70;		/* MediaTek */
	hci_set_drvdata(hdev, c);
	SET_HCIDEV_DEV(hdev, c->dev);
	hdev->open = bt_open;
	hdev->close = bt_close;
	hdev->flush = bt_flush;
	hdev->send = bt_send;
	hdev->setup = bt_setup_dev;
	hdev->set_bdaddr = bt_set_bdaddr;
	/*
	 * Needed: the device is removed inside the PM notifier chain (Bluetooth off before a sleep); removing the
	 * core's own notifier there would wait for the chain it runs in.
	 */
	hci_set_quirk(hdev, HCI_QUIRK_NO_SUSPEND_NOTIFIER);
	if (!bacmp(&c->bdaddr, BDADDR_ANY))
		hci_set_quirk(hdev, HCI_QUIRK_INVALID_BDADDR);
	ret = bt_func(c, true);
	if (ret)
		goto err;
	c->bt_bad = 0;
	mutex_lock(&c->bt_rx_lock);
	c->hdev = hdev;
	mutex_unlock(&c->bt_rx_lock);
	ret = hci_register_dev(hdev);
	if (ret < 0) {
		mutex_lock(&c->bt_rx_lock);
		c->hdev = NULL;
		mutex_unlock(&c->bt_rx_lock);
		bt_func(c, false);
		goto err;
	}
	c->bt_on = true;
	dev_info(c->dev, "Bluetooth device created\n");
	return 0;
err:
	hci_free_dev(hdev);
	return ret;
}

static bool id_fail_test;
module_param(id_fail_test, bool, 0644);
MODULE_PARM_DESC(id_fail_test, "test: treat every chip ID read as failed (exercises the fault record)");

/* power state as text; the CONNSYS registers only while the domain is on */
static void consys_diag(struct b6_consys *c, char *t, bool chip)
{
	int n = 0;

	if (c->spm)
		n += scnprintf(t + n, FAULT_LEN - n, "spm pwr_sta 0x%08x 2nd 0x%08x conn_pwr_con 0x%08x ",
			       readl(c->spm + DIAG_SPM_PWR_STA), readl(c->spm + DIAG_SPM_PWR_STA_2ND),
			       readl(c->spm + DIAG_SPM_CONN_PWR_CON));
	if (c->infra)
		n += scnprintf(t + n, FAULT_LEN - n, "prot 0x%08x sta 0x%08x prot1 0x%08x sta 0x%08x ",
			       readl(c->infra + DIAG_INFRA_PROT), readl(c->infra + DIAG_INFRA_PROT_STA),
			       readl(c->infra + DIAG_INFRA_PROT1), readl(c->infra + DIAG_INFRA_PROT1_STA));
	if (c->rgu)
		n += scnprintf(t + n, FAULT_LEN - n, "swsysrst 0x%08x ", readl(c->rgu + DIAG_RGU_SWSYSRST));
	n += scnprintf(t + n, FAULT_LEN - n, "vcn18 %d vcn28 %d vcn33 %d rpm %d",
		       regulator_is_enabled(c->vcn18), regulator_is_enabled(c->vcn28),
		       regulator_is_enabled(c->vcn33), pm_runtime_active(c->dev));
	if (chip)
		scnprintf(t + n, FAULT_LEN - n, " ip_ver 0x%08x conf 0x%x hw 0x%x fw 0x%x", c->ip_ver, c->conf_id,
			  c->hw_id, c->fw_id);
}

/* without the register window: assume it is (one power cycle too many does no harm) */
static bool conn_domain_on(struct b6_consys *c)
{
	return !c->spm || (readl(c->spm + DIAG_SPM_PWR_STA) & DIAG_SPM_PWR_STA_CONN);
}

/* for user space (status bar, Settings): sysfs attribute "fault" 0/1, a change uevent when it flips */
static ssize_t fault_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct b6_consys *c = dev_get_drvdata(dev);

	return sysfs_emit(buf, "%d\n", READ_ONCE(c->id_fails) >= 2);
}
static DEVICE_ATTR_RO(fault);

static void consys_fault_event(struct b6_consys *c, bool fault)
{
	char *env[] = { fault ? "B6_CONSYS_FAULT=1" : "B6_CONSYS_FAULT=0", NULL };

	kobject_uevent_env(&c->dev->kobj, KOBJ_CHANGE, env);
}

/* after every chip ID read of a power-on */
static void consys_id_result(struct b6_consys *c, bool ok)
{
	if (ok) {
		if (c->id_fails >= 2) {
			c->fault_end = ktime_get_real_seconds();
			dev_warn(c->dev, "chip ID back after %u failed power-ons\n", c->id_fails);
			WRITE_ONCE(c->id_fails, 0);
			consys_fault_event(c, false);
		}
		c->id_fails = 0;
		return;
	}
	c->id_fails++;
	if (c->id_fails < 2)
		return;
	if (c->id_fails == 2) {
		c->fault_total++;
		if (c->fault_total == 1) {
			c->fault_time = ktime_get_real_seconds();
			consys_diag(c, c->fault[0], true);
			c->fault[1][0] = 0;
		}
		dev_err(c->dev, "chip ID failed twice in a row: debugfs b6consys/fault\n");
		consys_fault_event(c, true);
	}
}

static void consys_off(struct b6_consys *c)
{
	bt_off(c);
	wifi_off(c);
	btif_stop(c);
	pm_runtime_put_sync(c->dev);
	reset_control_deassert(c->rst);
	regulator_disable(c->vcn28);
	pins(c, false);
	regulator_disable(c->vcn33);
	regulator_disable(c->vcn18);
	c->on = 0;
	c->users = 0;
	c->off_time = ktime_get();
	if (c->id_fails == 2 && c->fault_total == 1 && !c->fault[1][0])
		consys_diag(c, c->fault[1], false);
	if (c->id_fails < 3)			/* a standing fault repeats at every wake: not into the log */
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

/*
 * Firmware log rings in the shared memory, as the stock connsys debug utility sets them up for MT6765
 * (connsys_fw_log_parameter: EMI +0x36500, 192 KB; header: per radio base/size, state 1 at +32, "EMIFWLOG"
 * at +56; per ring read +0, write +4, data +32). The firmware writes, b6consys/fwlog reads and frees.
 */
#define CONNLOG_OFF		0x36500
#define CONNLOG_TOTAL		(192 * 1024)
#define CONNLOG_MCU		64
#define CONNLOG_MCU_SIZE	(16 * 1024)
#define CONNLOG_WIFI		(CONNLOG_MCU + CONNLOG_MCU_SIZE + 64)
#define CONNLOG_WIFI_SIZE	(64 * 1024)
#define CONNLOG_BT		(CONNLOG_WIFI + CONNLOG_WIFI_SIZE + 64)
#define CONNLOG_BT_SIZE		(64 * 1024)
#define CONNLOG_GPS		(CONNLOG_BT + CONNLOG_BT_SIZE + 64)
#define CONNLOG_GPS_SIZE	(32 * 1024)

static void connlog_setup(struct b6_consys *c)
{
	u8 *l = c->emi + CONNLOG_OFF;
	static const u32 hdr[] = { CONNLOG_MCU, CONNLOG_MCU_SIZE, CONNLOG_WIFI, CONNLOG_WIFI_SIZE,
				   CONNLOG_BT, CONNLOG_BT_SIZE, CONNLOG_GPS, CONNLOG_GPS_SIZE, 1 };
	int i;

	static_assert(CONNLOG_GPS + 32 + CONNLOG_GPS_SIZE <= CONNLOG_TOTAL);
	memset(l, 0, CONNLOG_TOTAL);
	for (i = 0; i < ARRAY_SIZE(hdr); i++)
		put_unaligned_le32(hdr[i], l + 4 * i);
	memcpy(l + 56, "EMIFWLOG", 8);
	wmb();
}

/* new bytes of one ring (read..write), marks them read */
static size_t connlog_take(struct b6_consys *c, u32 ring, u32 size, char *out, size_t max)
{
	u8 *r = c->emi + CONNLOG_OFF + ring;
	u32 rd = get_unaligned_le32(r), wr = get_unaligned_le32(r + 4);
	size_t n = 0;

	rmb();
	if (rd >= size || wr >= size)
		return scnprintf(out, max, "[ring 0x%x: bad pointers r %u w %u]\n", ring, rd, wr);
	while (rd != wr && n < max) {
		out[n++] = r[32 + rd];
		rd = (rd + 1) % size;
	}
	put_unaligned_le32(rd, r);
	wmb();
	return n;
}

static ssize_t fwlog_read(struct file *f, char __user *ub, size_t len, loff_t *pos)
{
	struct b6_consys *c = f->private_data;
	size_t max = CONNLOG_WIFI_SIZE + CONNLOG_MCU_SIZE + 128, n;
	char *buf;
	ssize_t ret;

	if (!c->emi)
		return -ENODEV;
	if (*pos)
		return 0;	/* one snapshot per open */
	buf = kvmalloc(max, GFP_KERNEL);
	if (!buf)
		return -ENOMEM;
	n = scnprintf(buf, max, "== wifi\n");
	n += connlog_take(c, CONNLOG_WIFI, CONNLOG_WIFI_SIZE, buf + n, CONNLOG_WIFI_SIZE);
	n += scnprintf(buf + n, max - n, "\n== mcu\n");
	n += connlog_take(c, CONNLOG_MCU, CONNLOG_MCU_SIZE, buf + n, min_t(size_t, max - n, CONNLOG_MCU_SIZE));
	ret = simple_read_from_buffer(ub, len, pos, buf, n);
	kvfree(buf);
	return ret;
}

static const struct file_operations fwlog_fops = { .owner = THIS_MODULE, .open = simple_open, .read = fwlog_read };

static int consys_on(struct b6_consys *c, int mode)
{
	u32 v;
	int ret, i;
	s64 since = ktime_ms_delta(ktime_get(), c->off_time);

	if (c->off_time && since < CONSYS_OFF_SETTLE_MS)
		msleep(CONSYS_OFF_SETTLE_MS - since);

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
	c->wifi_used = false;
	c->ip_ver = 0;
	for (i = 0; i < POLL_TRIES; i++) {
		c->ip_ver = readl(c->misc + TOP_MISC_IP_VER);
		if (c->ip_ver == IP_VER_MT6765 && !id_fail_test)
			break;
		msleep(POLL_WAIT_MS);
	}
	if (id_fail_test)
		c->ip_ver = 0;
	c->tries = min(i + 1, POLL_TRIES);
	c->conf_id = readl(c->misc + TOP_MISC_CONF_ID);
	c->hw_id = readl(c->mcu + MCU_HW_ID);
	c->fw_id = readl(c->mcu + MCU_FW_ID);
	consys_id_result(c, c->ip_ver == IP_VER_MT6765);
	if (c->id_fails < 3)
		dev_info(c->dev, "on: ip_ver 0x%08x (%d tries) conf 0x%x hw 0x%x fw 0x%x%s\n", c->ip_ver, c->tries,
			 c->conf_id, c->hw_id, c->fw_id, c->ip_ver == IP_VER_MT6765 ? "" : " - unexpected");
	if (mode < 2)
		return 0;
	if (c->ip_ver != IP_VER_MT6765 || !c->emi) {
		if (c->id_fails < 3)
			dev_err(c->dev, "no MCU boot: %s\n", c->emi ? "chip ID" : "no shared memory");
		return 0;
	}
	if (load_rom_patches(c))
		return 0;
	connlog_setup(c);	/* before the MCU boots, as stock */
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
	if (mode < 3 || c->boot_state != MCU_BOOT_DONE)
		return 0;
	msleep(20);				/* stock: msleep(20) at the end of the power-on */
	if (!c->btif || btif_start(c)) {
		dev_err(c->dev, "no BTIF\n");
		return 0;
	}
	c->on = 3;
	if (wmt_bringup(c) && c->rx_dma && !c->dma_bytes) {
		c->dma_failed = true;
		dev_err(c->dev, "nothing received by DMA: polled from the next start on, no Bluetooth\n");
	}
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

/* ---- debugfs ---- */

static ssize_t power_write(struct file *f, const char __user *ub, size_t len, loff_t *pos)
{
	struct b6_consys *c = f->private_data;
	unsigned int want;
	int ret;

	ret = kstrtouint_from_user(ub, len, 0, &want);
	if (ret)
		return ret;
	if (want > 3)
		return -EINVAL;
	mutex_lock(&c->lock);
	if (want && !c->on) {
		ret = consys_on(c, want);
		if (!ret)
			c->users |= CONSYS_USER_DEBUG;
	} else if (!want && c->on) {
		consys_off(c);		/* debug: off for every user (WiFi device removed first) */
	} else {
		ret = -EBUSY;
	}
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

/* "none", or the first fault of this boot: when, how often, the two power states, and the state now */
static ssize_t fault_read(struct file *f, char __user *ub, size_t len, loff_t *pos)
{
	struct b6_consys *c = f->private_data;
	char *t;
	int n;
	ssize_t ret;

	t = kmalloc(4 * FAULT_LEN, GFP_KERNEL);
	if (!t)
		return -ENOMEM;
	mutex_lock(&c->lock);
	if (!c->fault_total) {
		n = scnprintf(t, 4 * FAULT_LEN, "none\n");
	} else {
		n = scnprintf(t, 4 * FAULT_LEN, "faults %u first %lld %s failed power-ons in a row %u\n",
			      c->fault_total, c->fault_time, c->id_fails >= 2 ? "standing" : "over", c->id_fails);
		if (c->id_fails < 2)
			n += scnprintf(t + n, 4 * FAULT_LEN - n, "last end %lld\n", c->fault_end);
		n += scnprintf(t + n, 4 * FAULT_LEN - n, "on:  %s\noff: %s\nnow: ", c->fault[0], c->fault[1]);
		consys_diag(c, t + n, false);
		n += strlen(t + n);
		n += scnprintf(t + n, 4 * FAULT_LEN - n, " on %d\n", c->on);
	}
	mutex_unlock(&c->lock);
	ret = simple_read_from_buffer(ub, len, pos, t, n);
	kfree(t);
	return ret;
}

static const struct file_operations fault_fops = { .owner = THIS_MODULE, .open = simple_open, .read = fault_read };

static ssize_t wmt_read(struct file *f, char __user *ub, size_t len, loff_t *pos)
{
	struct b6_consys *c = f->private_data;
	char t[1024];
	int n, i;

	mutex_lock(&c->lock);
	n = scnprintf(t, sizeof(t),
		      "steps %d result %d regs 0x%x 0x%x 0x%x adie %4phN cal %d crc_err %u other %u dropped %u full %d\n"
		      "irq %s, without data %u, polled bytes %u\n",
		      c->wmt_step, c->wmt_err, c->wmt_regs[0], c->wmt_regs[1], c->wmt_regs[2], c->adie, c->cal_len,
		      c->crc_errors, c->unsolicited, c->rx_dropped, c->stp_full, c->irq_mode == 2 ? "high" : c->irq_mode ? "low" : "off",
		      c->irq_none, c->rx_polled);
	n += scnprintf(t + n, sizeof(t) - n,
		       "rx %s: interrupts %u bytes %u without interrupt %u; repeats %u%s; bluetooth %s, bad packets %u\n",
		       c->rx_dma ? "dma" : "polled", c->dma_irqs, c->dma_bytes, c->dma_late, c->retransmits,
		       c->stp_dead ? " (dead)" : "", c->bt_on ? "on" : "off", c->bt_bad);
	for (i = 0; i < ARRAY_SIZE(c->irq_snap) && i < c->irq_none; i++)
		n += scnprintf(t + n, sizeof(t) - n, "  IIR 0x%x LSR 0x%x IER 0x%x\n", c->irq_snap[i][0],
			       c->irq_snap[i][1], c->irq_snap[i][2]);
	mutex_unlock(&c->lock);
	return simple_read_from_buffer(ub, len, pos, t, n);
}

static const struct file_operations power_fops = {
	.owner = THIS_MODULE, .open = simple_open, .read = power_read, .write = power_write,
};
static const struct file_operations ids_fops = { .owner = THIS_MODULE, .open = simple_open, .read = ids_read };
static const struct file_operations wmt_fops = { .owner = THIS_MODULE, .open = simple_open, .read = wmt_read };

/* btif_irq: "off" (default), "low" (DT, stock) or "high"; applied at the next power-on with BTIF; only while off */
static ssize_t btif_irq_write(struct file *f, const char __user *ub, size_t len, loff_t *pos)
{
	struct b6_consys *c = f->private_data;
	char t[8] = { };
	int ret = len;

	if (copy_from_user(t, ub, min(len, sizeof(t) - 1)))
		return -EFAULT;
	mutex_lock(&c->lock);
	if (c->on)
		ret = -EBUSY;
	else if (sysfs_streq(t, "high"))
		c->irq_mode = 2;
	else if (sysfs_streq(t, "low"))
		c->irq_mode = 1;
	else if (sysfs_streq(t, "off"))
		c->irq_mode = 0;
	else
		ret = -EINVAL;
	mutex_unlock(&c->lock);
	return ret;
}

static const struct file_operations btif_irq_fops = { .owner = THIS_MODULE, .open = simple_open,
						     .write = btif_irq_write };

/* wifi: write 1 = create the WiFi MAC device (needs power 3 with a complete bring-up), 0 = remove it */
/* full start for a user; a CONN domain left on by V1 gives chip ID 0 the first time (W1/W3a): off once, retry */
static int consys_get(struct b6_consys *c, unsigned long user)
{
	int i;

	for (i = 0; i < 2 && c->on != 3; i++) {
		if (c->on)
			consys_off(c);
		consys_on(c, 3);
		if (c->on == 3 && c->dma_failed && c->rx_dma)
			consys_off(c);			/* again, polled */
	}
	if (c->on != 3 || c->wmt_err || c->wmt_step < 21) {
		dev_err(c->dev, "start failed: state %d, WMT step %d err %d\n", c->on, c->wmt_step, c->wmt_err);
		if (!c->users)
			consys_off(c);
		return -EIO;
	}
	c->users |= user;
	return 0;
}

static void consys_put(struct b6_consys *c, unsigned long user)
{
	c->users &= ~user;
	if (!c->users && c->on)
		consys_off(c);
}

/* WiFi on/off with c->lock held */
static int wifi_start_locked(struct b6_consys *c)
{
	bool bt = false;
	int ret;

	if (c->wifi_on)
		return 0;
	if (c->on && c->wifi_used) {
		/*
		 * Bluetooth kept CONNSYS on and the WiFi firmware did not stop. mt76 cannot load it into a running
		 * WiFi MCU: power cycle, Bluetooth comes back as a new device (its connections are lost).
		 */
		bt = c->bt_on;
		dev_info(c->dev, "power cycle for WiFi%s\n", bt ? ", Bluetooth restarts" : "");
		consys_off(c);
	}
	ret = consys_get(c, CONSYS_USER_WIFI);
	if (ret)
		return ret;
	ret = wifi_on(c);
	if (ret)
		consys_put(c, CONSYS_USER_WIFI);
	if (bt)
		queue_work(system_long_wq, &c->bt_work);
	return ret;
}

/* Bluetooth on/off with c->lock held */
static int bt_start_locked(struct b6_consys *c)
{
	int ret;

	if (c->bt_on)
		return 0;
	ret = consys_get(c, CONSYS_USER_BT);
	if (ret)
		return ret;
	ret = bt_on(c);
	if (ret)
		consys_put(c, CONSYS_USER_BT);
	return ret;
}

static void bt_stop_locked(struct b6_consys *c)
{
	bt_off(c);
	consys_put(c, CONSYS_USER_BT);
}

/* wanted state (rfkill), or a dead link: off, and on again if nobody else keeps CONNSYS powered */
static void bt_work_fn(struct work_struct *w)
{
	struct b6_consys *c = container_of(w, struct b6_consys, bt_work);
	bool failed = false;
	int ret;

	mutex_lock(&c->lock);
	if (c->bt_on && (READ_ONCE(c->bt_block) || c->stp_dead)) {
		bt_stop_locked(c);
		dev_info(c->dev, "Bluetooth off\n");
	}
	/*
	 * Without an address the controller would be useless to BlueZ. systemd-rfkill restores an unblocked switch
	 * early at boot: the start then waits for the address (bt_address_store).
	 */
	if (!READ_ONCE(c->bt_block) && !c->bt_on && bacmp(&c->bdaddr, BDADDR_ANY)) {
		ret = bt_start_locked(c);
		if (ret) {
			dev_err(c->dev, "Bluetooth start failed: %d, blocked again\n", ret);
			WRITE_ONCE(c->bt_block, true);
			failed = true;
		}
	}
	mutex_unlock(&c->lock);
	if (failed)
		rfkill_set_sw_state(c->bt_rfk, true);
}

/* as wifi_set_block: only the wish; removing hci0 unregisters its rfkill switch, which takes the core's lock */
static int bt_set_block(void *data, bool blocked)
{
	struct b6_consys *c = data;

	WRITE_ONCE(c->bt_block, blocked);
	queue_work(system_long_wq, &c->bt_work);
	return 0;
}

static const struct rfkill_ops bt_rfkill_ops = {
	.set_block = bt_set_block,
};

static void wifi_stop_locked(struct b6_consys *c)
{
	/* the next WiFi on starts from a powered-off CONNSYS, or, with Bluetooth on, from a stopped WiFi firmware */
	wifi_off(c);
	consys_put(c, CONSYS_USER_WIFI);
	if (c->on && c->wifi_used && c->conn_on) {
		u32 v = readl(c->conn_on);

		c->wifi_used = v & CONN_ON_MISC_N9_RDY;
		dev_info(c->dev, "WiFi firmware %s (0x%x), CONNSYS stays on\n", c->wifi_used ? "still runs" : "stopped", v);
	}
}

/*
 * rfkill: set_block only records the wanted state; the work switches. Removing mt76 unregisters its wiphy and
 * that wiphy's own rfkill, which takes the rfkill core lock set_block is called under.
 */
static void wifi_work_fn(struct work_struct *w)
{
	struct b6_consys *c = container_of(w, struct b6_consys, wifi_work);
	bool failed = false;
	int ret;

	mutex_lock(&c->lock);
	if (READ_ONCE(c->wifi_block)) {
		if (c->wifi_on || (c->users & CONSYS_USER_WIFI)) {
			wifi_stop_locked(c);
			dev_info(c->dev, "WiFi off (rfkill)\n");
		}
	} else if (!c->wifi_on) {
		ret = wifi_start_locked(c);
		if (ret) {
			dev_err(c->dev, "WiFi start failed: %d, blocked again\n", ret);
			WRITE_ONCE(c->wifi_block, true);
			failed = true;
		}
	}
	mutex_unlock(&c->lock);
	if (failed)
		rfkill_set_sw_state(c->rfk, true);
}

static int wifi_set_block(void *data, bool blocked)
{
	struct b6_consys *c = data;

	WRITE_ONCE(c->wifi_block, blocked);
	queue_work(system_long_wq, &c->wifi_work);
	return 0;
}

static const struct rfkill_ops wifi_rfkill_ops = {
	.set_block = wifi_set_block,
};

static bool wifi_boot;
module_param(wifi_boot, bool, 0444);
MODULE_PARM_DESC(wifi_boot, "start WiFi at boot (rfkill unblocked); default: blocked until user space unblocks it");

static ssize_t wifi_write(struct file *f, const char __user *ub, size_t len, loff_t *pos)
{
	struct b6_consys *c = f->private_data;
	char t[8] = { };
	int ret = 0;

	if (copy_from_user(t, ub, min(len, sizeof(t) - 1)))
		return -EFAULT;
	if (!sysfs_streq(t, "1") && !sysfs_streq(t, "0"))
		return -EINVAL;
	flush_work(&c->wifi_work);
	mutex_lock(&c->lock);
	if (sysfs_streq(t, "1")) {
		if (c->wifi_on) {
			ret = -EBUSY;
		} else {
			ret = wifi_start_locked(c);
			if (!ret)
				WRITE_ONCE(c->wifi_block, false);
		}
	} else {
		wifi_stop_locked(c);
		WRITE_ONCE(c->wifi_block, true);
	}
	mutex_unlock(&c->lock);
	/* debugfs is synchronous (b6-wifi waits for the result); the rfkill switch follows */
	if (c->rfk && !ret)
		rfkill_set_sw_state(c->rfk, READ_ONCE(c->wifi_block));
	return ret ?: len;
}

static ssize_t wifi_read(struct file *f, char __user *ub, size_t len, loff_t *pos)
{
	struct b6_consys *c = f->private_data;
	char t[4];

	return simple_read_from_buffer(ub, len, pos, t, scnprintf(t, sizeof(t), "%d\n", c->wifi_on));
}

static const struct file_operations wifi_fops = { .owner = THIS_MODULE, .open = simple_open,
						  .read = wifi_read, .write = wifi_write };

/*
 * peek: MCU-side reads with WMT REG_READ (the ROM's WMT handler reads the address itself, so MCU-local memory such
 * as the ROM is reachable; the host window at 0x18090000 only reaches the WiFi MAC bus). Read-only: opcode 0x08,
 * type 2 = read, as the stock bring-up's three reads. Write "ADDR WORDS" (WORDS <= PEEK_MAX, ADDR 4-aligned),
 * then read the words as little-endian binary; reading stops at the first failed command (count in the kernel log).
 */
#define PEEK_MAX	(1 << 18)

static int wmt_peek_word(struct b6_consys *c, u32 addr, u32 *val, u8 *evt)
{
	u8 cmd[20] = { 0x01, 0x08, 0x10, 0x00, 0x02, 0x01, 0x00, 0x01, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff, 0xff, 0xff };
	int ret;

	put_unaligned_le32(addr, cmd + 8);
	ret = stp_send(c, STP_TYPE_WMT, cmd, sizeof(cmd));
	if (ret)
		return ret;
	ret = wmt_wait(c, cmd[1], evt, EVT_MAX, 1000);
	if (ret < 0)
		return ret;
	if (ret < 16 || evt[4])
		return -EIO;
	*val = get_unaligned_le32(evt + 12);
	return 0;
}

static ssize_t peek_write(struct file *f, const char __user *ub, size_t len, loff_t *pos)
{
	struct b6_consys *c = f->private_data;
	char t[32] = { };
	u32 addr, n, i, val;
	ktime_t t0;
	u8 *evt;
	int ret = 0;

	if (copy_from_user(t, ub, min(len, sizeof(t) - 1)))
		return -EFAULT;
	if (sscanf(t, "%x %u", &addr, &n) != 2 || !n || n > PEEK_MAX || addr & 3)
		return -EINVAL;
	evt = kmalloc(EVT_MAX, GFP_KERNEL);
	if (!evt)
		return -ENOMEM;
	mutex_lock(&c->lock);
	if (c->on != 3 || c->wmt_err || c->wmt_step < 21) {
		ret = -ENODEV;
		goto out;
	}
	if (!c->peek) {
		c->peek = vmalloc(PEEK_MAX * 4);
		if (!c->peek) {
			ret = -ENOMEM;
			goto out;
		}
	}
	t0 = ktime_get();
	for (i = 0; i < n; i++) {
		ret = wmt_peek_word(c, addr + 4 * i, &val, evt);
		if (ret)
			break;
		put_unaligned_le32(val, c->peek + 4 * i);
		if (!(i & 1023))
			cond_resched();
	}
	c->peek_len = 4 * i;
	dev_info(c->dev, "peek 0x%08x: %u of %u words in %lld ms: %d\n", addr, i, n,
		 ktime_ms_delta(ktime_get(), t0), ret);
	ret = i ? 0 : ret;
out:
	mutex_unlock(&c->lock);
	kfree(evt);
	return ret ?: len;
}

static ssize_t peek_read(struct file *f, char __user *ub, size_t len, loff_t *pos)
{
	struct b6_consys *c = f->private_data;
	ssize_t ret;

	mutex_lock(&c->lock);
	ret = c->peek ? simple_read_from_buffer(ub, len, pos, c->peek, c->peek_len) : 0;
	mutex_unlock(&c->lock);
	return ret;
}

static const struct file_operations peek_fops = { .owner = THIS_MODULE, .open = simple_open,
						  .read = peek_read, .write = peek_write };

/* ---- probe ---- */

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

/* BTIF registers, clock and RX interrupt (optional: without them only W1/W3a) */
static int btif_setup(struct platform_device *pdev, struct b6_consys *c)
{
	struct device *dev = &pdev->dev;
	int i;

	c->btif = devm_platform_ioremap_resource_byname(pdev, "btif");
	if (IS_ERR(c->btif))
		return PTR_ERR(c->btif);
	c->btif_clk = devm_clk_get(dev, "btif");
	if (IS_ERR(c->btif_clk))
		return PTR_ERR(c->btif_clk);
	c->btif_irq = platform_get_irq_byname(pdev, "btif");
	if (c->btif_irq < 0)
		return c->btif_irq;
	INIT_KFIFO(c->rx_fifo);
	spin_lock_init(&c->rx_lock);
	INIT_WORK(&c->rx_work, stp_rx_work);
	INIT_DELAYED_WORK(&c->rto_work, stp_rto_work);
	for (i = 0; i < ARRAY_SIZE(c->txb); i++) {
		c->txb[i] = devm_kmalloc(dev, STP_FRAME_MAX, GFP_KERNEL);
		if (!c->txb[i])
			return -ENOMEM;
	}
	/* RX by DMA; without it RX is polled during WMT commands: WiFi works, Bluetooth does not */
	c->rxd = devm_platform_ioremap_resource_byname(pdev, "btif-rx-dma");
	c->dma_clk = devm_clk_get(dev, "apdma");
	c->dma_irq = platform_get_irq_byname_optional(pdev, "btif-rx-dma");
	if (!IS_ERR(c->rxd) && !IS_ERR(c->dma_clk) && c->dma_irq > 0)
		c->ring = dmam_alloc_coherent(dev, RXD_SIZE, &c->ring_dma, GFP_KERNEL);
	c->dma_want = true;
	if (!c->ring)
		dev_warn(dev, "no BTIF RX DMA: polled, no Bluetooth\n");
	return 0;
}

/* Bluetooth address for the next start (root only; user space keeps it, as the WiFi MAC) */
static ssize_t bt_address_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct b6_consys *c = dev_get_drvdata(dev);

	return sysfs_emit(buf, "%pMR\n", &c->bdaddr);
}

static ssize_t bt_address_store(struct device *dev, struct device_attribute *attr, const char *buf, size_t len)
{
	struct b6_consys *c = dev_get_drvdata(dev);
	u8 a[6];

	if (!mac_pton(buf, a))
		return -EINVAL;
	mutex_lock(&c->lock);
	baswap(&c->bdaddr, (bdaddr_t *)a);
	mutex_unlock(&c->lock);
	queue_work(system_long_wq, &c->bt_work);	/* an unblocked switch waited for it */
	return len;
}
static DEVICE_ATTR(bt_address, 0600, bt_address_show, bt_address_store);

static struct attribute *consys_attrs[] = { &dev_attr_fault.attr, &dev_attr_bt_address.attr, NULL };
static const struct attribute_group consys_group = { .attrs = consys_attrs };

static void __iomem *consys_map(struct platform_device *pdev, const char *name)
{
	struct resource *res = platform_get_resource_byname(pdev, IORESOURCE_MEM, name);
	void __iomem *p;

	if (!res)
		return IOMEM_ERR_PTR(-EINVAL);
	p = devm_ioremap(&pdev->dev, res->start, resource_size(res));
	return p ?: IOMEM_ERR_PTR(-ENOMEM);
}

static int b6_consys_pm_notify(struct notifier_block *nb, unsigned long action, void *data);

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
	mutex_init(&c->tx_lock);
	mutex_init(&c->bt_rx_lock);
	skb_queue_head_init(&c->bt_txq);
	INIT_WORK(&c->bt_tx_work, bt_tx_work_fn);
	INIT_WORK(&c->bt_work, bt_work_fn);
	c->bt_block = true;
	c->bt_wq = devm_alloc_ordered_workqueue(dev, "b6-bt", WQ_HIGHPRI);
	if (!c->bt_wq)
		return -ENOMEM;
	spin_lock_init(&c->evt_lock);
	init_waitqueue_head(&c->evt_wait);
	/* MCU config and TOP_MISC lie inside the WiFi MAC window (0x18000000, 1 MB, mt76 claims it): mapped,
	 * not claimed
	 */
	c->mcu = consys_map(pdev, "mcu");
	if (IS_ERR(c->mcu))
		return PTR_ERR(c->mcu);
	c->misc = consys_map(pdev, "top-misc");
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
	ret = btif_setup(pdev, c);
	if (ret) {
		dev_warn(dev, "no BTIF (%d): no WMT\n", ret);
		c->btif = NULL;
	}
	ret = devm_pm_runtime_enable(dev);
	if (ret)
		return ret;
	/*
	 * The PM core leaves this device and its power domain alone in a system sleep: genpd_finish_resume() switches
	 * every domain on at each resume, also one that runtime PM had switched off, here without the CONNSYS supplies.
	 * CONNSYS is off in every sleep (b6_consys_pm_notify), so there is nothing to suspend, resume or restore.
	 */
	dev_pm_syscore_device(dev, true);
	platform_set_drvdata(pdev, c);
	c->tx_mode = 2;		/* W3b trial 3: modes 0 and 1 lose patch bytes, byte-wise TX works */
	c->dbg = debugfs_create_dir("b6consys", NULL);
	debugfs_create_file("power", 0600, c->dbg, c, &power_fops);
	debugfs_create_file("ids", 0400, c->dbg, c, &ids_fops);
	debugfs_create_file("wmt", 0400, c->dbg, c, &wmt_fops);
	/* shared with their drivers (scpsys, syscon, watchdog): mapped, not claimed; only read */
	c->spm = devm_ioremap(dev, DIAG_SPM, DIAG_SIZE);
	c->infra = devm_ioremap(dev, DIAG_INFRA, DIAG_SIZE);
	c->conn_on = devm_ioremap(dev, CONN_ON_MISC, 4);
	c->rgu = devm_ioremap(dev, DIAG_RGU, DIAG_SIZE);
	debugfs_create_file("fault", 0400, c->dbg, c, &fault_fops);
	ret = devm_device_add_group(dev, &consys_group);
	if (ret)
		return ret;
	if (c->btif) {
		debugfs_create_file("btif_irq", 0200, c->dbg, c, &btif_irq_fops);
		debugfs_create_bool("btif_dma", 0600, c->dbg, &c->dma_want);
		debugfs_create_u32("btif_tx", 0600, c->dbg, &c->tx_mode);
		debugfs_create_u32("patch_gap_us", 0600, c->dbg, &c->patch_gap_us);
		debugfs_create_file("wifi", 0600, c->dbg, c, &wifi_fops);
		debugfs_create_file("fwlog", 0400, c->dbg, c, &fwlog_fops);
		debugfs_create_file("peek", 0600, c->dbg, c, &peek_fops);
	}
	INIT_WORK(&c->wifi_work, wifi_work_fn);
	c->wifi_block = !wifi_boot;
	if (c->btif) {
		c->rfk = rfkill_alloc("b6-consys-wifi", dev, RFKILL_TYPE_WLAN, &wifi_rfkill_ops, c);
		if (c->rfk) {
			/*
			 * Persistent: no sync to the global state. With CONFIG_RFKILL_INPUT (needs EXPERT to switch
			 * off) registering blocked also sets the global WLAN state to blocked, so mt76's wiphy switch
			 * (phyN) registers blocked: user space unblocks it (b6-wifi, as NetworkManager does).
			 */
			rfkill_init_sw_state(c->rfk, c->wifi_block);
			ret = rfkill_register(c->rfk);
			if (ret) {
				dev_warn(dev, "rfkill: %d\n", ret);
				rfkill_destroy(c->rfk);
				c->rfk = NULL;
			}
		}
		if (c->rfk && !c->wifi_block)
			queue_work(system_long_wq, &c->wifi_work);
	}
	if (c->ring) {
		c->bt_rfk = rfkill_alloc("b6-consys-bt", dev, RFKILL_TYPE_BLUETOOTH, &bt_rfkill_ops, c);
		if (c->bt_rfk) {
			rfkill_init_sw_state(c->bt_rfk, true);		/* persistent, see WiFi */
			ret = rfkill_register(c->bt_rfk);
			if (ret) {
				dev_warn(dev, "rfkill bt: %d\n", ret);
				rfkill_destroy(c->bt_rfk);
				c->bt_rfk = NULL;
			}
		}
	}
	c->pm_nb.notifier_call = b6_consys_pm_notify;
	register_pm_notifier(&c->pm_nb);
	dev_info(dev, "ready (off), shared memory %pa, BTIF %s, WiFi %s\n", &c->emi_base, c->btif ? "yes" : "no",
		 !c->rfk ? "debugfs only" : c->wifi_block ? "blocked" : "starting");
	return 0;
}

/*
 * System suspend with CONNSYS powered hangs the resume: the noirq phases leave the chip in a state mt76's
 * wiphy_resume cannot talk to (#114, last callback wiphy_resume, then watchdog). So WiFi goes off before the
 * sleep and starts again after it (wlan0 disappears and comes back, as with rfkill block/unblock; user space sets
 * MAC and connection again). Other users (debugfs power) still refuse the sleep.
 */
static int b6_consys_pm_notify(struct notifier_block *nb, unsigned long action, void *data)
{
	struct b6_consys *c = container_of(nb, struct b6_consys, pm_nb);
	int on, i, ret = NOTIFY_OK;
	unsigned long users;

	switch (action) {
	case PM_SUSPEND_PREPARE:
	case PM_HIBERNATION_PREPARE:
		flush_work(&c->wifi_work);
		flush_work(&c->bt_work);
		mutex_lock(&c->lock);
		if (c->bt_on) {
			bt_stop_locked(c);
			c->bt_resume = true;
			dev_info(c->dev, "Bluetooth off for system sleep\n");
		}
		if (c->wifi_on || (c->users & CONSYS_USER_WIFI)) {
			wifi_stop_locked(c);
			c->wifi_resume = true;
			dev_info(c->dev, "WiFi off for system sleep\n");
		}
		on = c->on;
		users = c->users;
		mutex_unlock(&c->lock);
		if (on) {
			dev_warn(c->dev, "suspend refused: CONNSYS on (level %d, users %#lx)\n", on, users);
			ret = notifier_from_errno(-EBUSY);
		}
		return ret;
	case PM_POST_SUSPEND:
	case PM_POST_HIBERNATION:
		mutex_lock(&c->lock);
		/*
		 * The CONN domain stays off across a system sleep (dev_pm_syscore_device in the probe). Should it be on
		 * nevertheless while nobody uses CONNSYS: genpd cannot switch it off without the CONNSYS supplies, and
		 * the chip then holds its 26 MHz request (SPM r13 CONN_STATE | CONN_SRCCLKENA, req_sta bit 10; debug_flag
		 * 0x110fc instead of 0x110ff): every sleep drew ~20 mA instead of ~7 mA (2026-12-18: battery empty in
		 * standby). So: the normal power-on to the chip ID (supplies, reset, domain) and off again, as debugfs
		 * power 1, 0; here, before user space can suspend again. A power-on without the chip ID is repeated once
		 * (as a start for a user does); a standing fault (b6consys/fault) gets one attempt per wake.
		 */
		if (!c->on && conn_domain_on(c)) {
			dev_warn(c->dev, "CONN domain on after a system sleep: switching it off\n");
			for (i = 0; i < 2; i++) {
				if (consys_on(c, 1)) {
					dev_warn(c->dev, "CONN domain off after resume failed\n");
					break;
				}
				consys_off(c);
				if (!c->id_fails || c->id_fails > 2)
					break;
			}
		}
		if (c->wifi_resume) {
			c->wifi_resume = false;
			if (!READ_ONCE(c->wifi_block))
				queue_work(system_long_wq, &c->wifi_work);
		}
		if (c->bt_resume) {
			c->bt_resume = false;
			if (!READ_ONCE(c->bt_block))
				queue_work(system_long_wq, &c->bt_work);
		}
		mutex_unlock(&c->lock);
		return NOTIFY_OK;
	}
	return NOTIFY_DONE;
}

static void b6_consys_remove(struct platform_device *pdev)
{
	struct b6_consys *c = platform_get_drvdata(pdev);

	unregister_pm_notifier(&c->pm_nb);
	if (c->rfk) {
		rfkill_unregister(c->rfk);
		rfkill_destroy(c->rfk);
	}
	if (c->bt_rfk) {
		rfkill_unregister(c->bt_rfk);
		rfkill_destroy(c->bt_rfk);
	}
	cancel_work_sync(&c->wifi_work);
	cancel_work_sync(&c->bt_work);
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
	vfree(c->peek);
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

MODULE_DESCRIPTION("Bigme B6 MT6765 CONNSYS power control and WMT bring-up (W1, W3a, W3b)");
MODULE_LICENSE("GPL");
