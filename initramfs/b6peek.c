/*
 * b6peek: read-only 32-bit register reads through /dev/mem (mainline test init; busybox has no devmem).
 *
 * Usage: b6peek ADDR [COUNT]     prints COUNT (default 1, max 1024) words from ADDR (4-byte aligned).
 * Never writes: /dev/mem is opened O_RDONLY and mapped PROT_READ.
 *
 * Only the blocks in blks[] may be read (display path; the always-on clock/PLL blocks and SPM for the power
 * work), and the whole range must lie in one block.
 * Reading a multimedia block with its power domain or clock off can stall the bus and freeze the SoC
 * (M4-1 trial 1, 2026-12-08: freeze after a larb0 read with the SMI clocks presumably gated), so before
 * the read: blocks marked dis need SPM PWR_STATUS and PWR_STATUS_2ND bit 3 (DIS) set, and their
 * mmsys CG_CON0 bits (1 = gated) clear. These guard reads touch only SPM and mmsys config.
 * Exit: 0 ok, 1 I/O failure, 2 usage or refused, 3 block powered or clocked off (nothing read).
 * B6PEEK_MEM overrides /dev/mem (self-test: a sparse file).
 */
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#define SPM_BASE	0x10006000u
#define SPM_PWR_STA	0x180u
#define SPM_PWR_STA2	0x184u
#define DIS_BIT		(1u << 3)
#define MMSYS_BASE	0x14000000u
#define MM_CG_CON0	0x100u

struct blk {
	const char *name;
	uint32_t base, len;
	int dis;		/* needs the DIS power domain */
	uint32_t cg_mask;	/* CG_CON0 bits that must be 0 */
};

static const struct blk blks[] = {
	{ "topckgen", 0x10000000, 0x1000, 0, 0 },	/* always-on clock blocks (power work, docs/power-mainline.md) */
	{ "infracfg_ao", 0x10001000, 0x1000, 0, 0 },
	{ "apmixedsys", 0x1000c000, 0x1000, 0, 0 },
	{ "mcucfg", 0x10200000, 0x1000, 0, 0 },	/* CPU subsystem config, DCM (always on) */
	{ "chn0_emi", 0x1022d000, 0x1000, 0, 0 },
	{ "chn1_emi", 0x10235000, 0x1000, 0, 0 },
	{ "sspm_mbox3", 0x10480000, 0x100, 0, 0 },	/* SSPM mailbox 3 = MCDI (SRAM, plain reads, no IRQ) */
	{ "dvfsrc", 0x10012000, 0x1000, 0, 0 },	/* DVFSRC (always on; b6-pm P4) */
	{ "atf_log", 0xbff30000, 0x40000, 0, 0 },	/* LK mblock-8-atf-log-reserved (DRAM, no-map: read() refuses it) */
	{ "spm", SPM_BASE, 0x1000, 0, 0 },
	{ "toprgu_nonrst", 0x10007020, 0x10, 0, 0 },	/* TOPRGU NONRST_REG/REG2 (storage, survive the WDT reset; reboot mode) */
	{ "thermal", 0x1100b000, 0x1000, 0, 0 },	/* thermal controller (clocked while mtk-thermal is bound) */
	{ "auxadc", 0x11001000, 0x1000, 0, 0 },	/* AP AUXADC (clocked while mtk-thermal is bound) */
	{ "iocfg", 0x10002000, 0xe00, 0, 0 },	/* pin pad config lt/lm/lb/bl/rr/rb/rt (drive, pull; always on) */
	{ "musb_ep", 0x11200100, 0x100, 0, 0 },
	{ "u2phy", 0x11cc0800, 0x100, 0, 0 },	/* USB2 T-PHY port bank (26 MHz ref, always on): DTM0/DTM1 force bits */	/* musb flat endpoint CSRs only (FIFO data registers 0x20-0x5f excluded: reads pop data) */
	{ "mipi_tx0", 0x11c80000, 0x1000, 0, 0 },
	{ "mmsys_config", MMSYS_BASE, 0x1000, 1, 0 },
	{ "disp_mutex", 0x14001000, 0x1000, 1, 0 },
	{ "smi_common", 0x14002000, 0x1000, 1, 1u << 19 },
	{ "smi_larb0", 0x14003000, 0x1000, 1, (1u << 19) | (1u << 20) },
	{ "disp_rdma0", 0x1400d000, 0x1000, 1, 1u << 10 },
	{ "dsi0", 0x14014000, 0x1000, 1, (1u << 17) | (1u << 28) },
};

static int fd;

static volatile uint32_t *map(uint32_t base, uint32_t len)
{
	void *p = mmap(NULL, len, PROT_READ, MAP_SHARED, fd, (off_t)base);

	if (p == MAP_FAILED) {
		fprintf(stderr, "b6peek: mmap 0x%x: %s\n", base, strerror(errno));
		exit(1);
	}
	return p;
}

static uint32_t rd1(uint32_t addr)
{
	volatile uint32_t *p = map(addr & ~0xfffu, 0x1000);
	uint32_t v = p[(addr & 0xfffu) / 4];

	munmap((void *)p, 0x1000);
	return v;
}

int main(int argc, char **argv)
{
	const char *memdev = getenv("B6PEEK_MEM") ? getenv("B6PEEK_MEM") : "/dev/mem";
	unsigned long long addr, count = 1, last;
	const struct blk *b = NULL;
	char *end;
	size_t i;

	if (argc < 2 || argc > 3) {
		fprintf(stderr, "usage: b6peek ADDR [COUNT]\n");
		return 2;
	}
	addr = strtoull(argv[1], &end, 0);
	if (*end || (addr & 3) || addr > 0xffffffffULL) {
		fprintf(stderr, "usage: b6peek ADDR [COUNT] (ADDR 4-byte aligned, 32-bit)\n");
		return 2;
	}
	if (argc == 3 && ((count = strtoull(argv[2], &end, 0)), *end || count < 1 || count > 1024)) {
		fprintf(stderr, "usage: b6peek ADDR [COUNT] (COUNT 1..1024)\n");
		return 2;
	}
	last = addr + count * 4 - 1;
	for (i = 0; i < sizeof(blks) / sizeof(blks[0]); i++)
		if (addr >= blks[i].base && last < (unsigned long long)blks[i].base + blks[i].len)
			b = &blks[i];
	if (!b) {
		fprintf(stderr, "b6peek: refused: 0x%llx..0x%llx is not inside one allowed block\n", addr, last);
		return 2;
	}
	fd = open(memdev, O_RDONLY | O_SYNC | O_CLOEXEC);
	if (fd < 0) {
		fprintf(stderr, "b6peek: %s: %s\n", memdev, strerror(errno));
		return 1;
	}
	if (b->dis) {
		uint32_t sta = rd1(SPM_BASE + SPM_PWR_STA), sta2 = rd1(SPM_BASE + SPM_PWR_STA2), cg;

		if (!(sta & DIS_BIT) || !(sta2 & DIS_BIT)) {
			fprintf(stderr, "b6peek: %s: DIS power domain off (PWR_STATUS %08x %08x): not read\n",
				b->name, sta, sta2);
			return 3;
		}
		cg = rd1(MMSYS_BASE + MM_CG_CON0);
		if (cg & b->cg_mask) {
			fprintf(stderr, "b6peek: %s: clock gated (CG_CON0 %08x, needs %08x clear): not read\n",
				b->name, cg, b->cg_mask);
			return 3;
		}
	}
	/* blocks may start inside a page (musb_ep): map from the page start, read only inside the block */
	uint32_t pbase = b->base & ~0xfffu;
	volatile uint32_t *p = map(pbase, b->len + (b->base - pbase));
	for (unsigned long long k = 0; k < count; k++) {
		unsigned long long a = addr + k * 4;
		printf("%08llx: %08x\n", a, p[(a - pbase) / 4]);
	}
	return 0;
}
