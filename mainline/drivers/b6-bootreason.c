// SPDX-License-Identifier: GPL-2.0
/*
 * b6-bootreason: tells the preloader/LK that this kernel started, as the stock kernel does.
 *
 * LK keeps a small "RAM console" (MediaTek mboot params, signature "DBGC") in the on-chip SRAM and passes its
 * place in /chosen/ram_console. Before it starts a kernel, LK sets the kernel part's exp_type to 1 (hardware
 * watchdog timeout); the stock kernel clears the whole kernel part in mboot_params_init(). A mainline kernel
 * left it alone, so every reboot looked like a crash: "RAM_CONSOLE detect abnormal boot exp_type:0x1", LK wrote
 * a crash dump to expdb and reset once more. That second pass cost about 10 s per reboot, one boot try of a
 * trial slot, and the reboot command in WDT_NONRST_REG2 (`reboot bootloader` ended in Linux; docs/bootloader.md
 * "LK after a mainline reboot").
 *
 * This file does what mboot_params_init() does to that region and nothing else: header check, off_linux,
 * sz_buffer, kernel part zeroed. A real hang still shows: the preloader records the watchdog status itself.
 * Only on the B6, only inside the SRAM window LK names in /chosen/non_secure_sram.
 */
#include <linux/init.h>
#include <linux/io.h>
#include <linux/kernel.h>
#include <linux/of.h>

#define MBOOT_SIG	0x43474244	/* "DBGC" */
#define MBOOT_DEF_SRAM	1
#define MBOOT_MIN	0x100
#define MBOOT_MAX	0x1000

/* header words (stock struct mboot_params_buffer) */
#define H_SIG		0x00
#define H_OFF_PL	0x04	/* preloader part: wdt_status first */
#define H_OFF_LPL	0x08
#define H_SZ_PL		0x0c
#define H_OFF_LK	0x10
#define H_OFF_LLK	0x14
#define H_SZ_LK		0x18
#define H_SZ_BUFFER	0x28
#define H_OFF_LINUX	0x2c	/* kernel part: fiq_step, exp_type, ... */

#define OFF_LINUX_DEFAULT 512

/* LK stores these properties as little-endian words, not as DT cells */
static int chosen_words(struct device_node *np, const char *name, u32 *out, int n)
{
	const __le32 *p;
	int len, i;

	p = of_get_property(np, name, &len);
	if (!p || len != n * (int)sizeof(u32))
		return -ENOENT;
	for (i = 0; i < n; i++)
		out[i] = le32_to_cpup(p + i);
	return 0;
}

static int __init b6_bootreason_init(void)
{
	u32 rc[4], sram[2], size, off_pl, sz_pl, off_lpl, off_lk, off_llk, sz_lk, off, wdt, fiq, exp;
	struct device_node *np;
	void __iomem *b;

	if (!of_machine_is_compatible("bigme,b6"))
		return 0;
	np = of_find_node_by_path("/chosen");
	if (!np)
		return 0;
	if (chosen_words(np, "ram_console", rc, 4) || chosen_words(np, "non_secure_sram", sram, 2)) {
		of_node_put(np);
		pr_info("b6-bootreason: no RAM console from LK\n");
		return 0;
	}
	of_node_put(np);
	size = rc[1];
	if (rc[2] != MBOOT_DEF_SRAM || size < MBOOT_MIN || size > MBOOT_MAX || (rc[0] & 3) || (size & 3) ||
	    rc[0] < sram[0] || rc[0] - sram[0] > sram[1] || size > sram[1] - (rc[0] - sram[0])) {
		pr_warn("b6-bootreason: RAM console %#x+%#x type %u not in the SRAM %#x+%#x: left alone\n",
			rc[0], size, rc[2], sram[0], sram[1]);
		return 0;
	}
	b = ioremap(rc[0], size);
	if (!b)
		return 0;
	off_pl = readl(b + H_OFF_PL);
	off_lpl = readl(b + H_OFF_LPL);
	sz_pl = readl(b + H_SZ_PL);
	off_lk = readl(b + H_OFF_LK);
	off_llk = readl(b + H_OFF_LLK);
	sz_lk = readl(b + H_SZ_LK);
	/* stock mboot_params_check_header(); a foreign header is not ours to repair */
	if (readl(b + H_SIG) != MBOOT_SIG || off_pl > size || off_lk > size || sz_pl > size || sz_lk > size ||
	    off_pl + ALIGN(sz_pl, 64) != off_lpl || off_lk + ALIGN(sz_lk, 64) != off_llk) {
		pr_warn("b6-bootreason: RAM console header not as expected (sig %#x): left alone\n", readl(b + H_SIG));
		goto out;
	}
	off = sz_lk ? off_llk + ALIGN(sz_lk, 64) : OFF_LINUX_DEFAULT;
	if (off < H_OFF_LINUX + 4 || (off & 3) || off > size - 8) {
		pr_warn("b6-bootreason: kernel part at %#x outside the RAM console (%#x): left alone\n", off, size);
		goto out;
	}
	wdt = off_pl && off_pl <= size - 4 ? readl(b + off_pl) : 0;
	fiq = readl(b + off);
	exp = readl(b + off + 4);
	writel(size, b + H_SZ_BUFFER);
	writel(off, b + H_OFF_LINUX);
	memset_io(b + off, 0, size - off);
	pr_info("b6-bootreason: RAM console %#x+%#x: kernel part at %#x cleared (wdt_status %#x, fiq_step %#x, exp_type %#x)\n",
		rc[0], size, off, wdt, fiq, exp);
out:
	iounmap(b);
	return 0;
}
device_initcall(b6_bootreason_init);
