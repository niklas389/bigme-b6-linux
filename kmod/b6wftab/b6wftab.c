// SPDX-License-Identifier: GPL-2.0
/*
 * b6wftab: read-only dump of the waveform tables the stock e-ink driver holds (stock kernel 4.19, V1), file
 * blocks and the tables it builds at load (GLX16, auto clean, 4-bit, local, DU3, ...): the oracle for porting
 * the table builders (docs/eink-driver.md "Stock mode pipeline").
 *
 * At load it calls the driver's own getters get_mode_virt_address(mode, clean) and get_mode_data_size(block)
 * for every mode code below and clean 0/1, checks the pointer (vmalloc or linear map) and the size (<= 16 MiB),
 * and copies the block. Nothing is written to the driver; no panel, PMIC or register access.
 * debugfs b6wftab/tables: per block a 16-byte header "B6WT", u32 mode, u32 clean, u32 bytes, then the block
 * (32 x u32 offsets, per offset: u16 frames, u16, frames x 1024 drive bytes). Waveform data: keep in work/.
 */
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/kprobes.h>
#include <linux/debugfs.h>
#include <linux/vmalloc.h>
#include <linux/mm.h>
#include <linux/string.h>

static const u32 modes[] = { 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x10, 0x11, 0x21, 0x40, 0x80, 0x84,
			     0x88, 0x89, 0x90, 0xa0, 0xa1, 0xa2, 0xb4, 0xb5, 0xb7 };
#define MAX_BLOCK (16u << 20)

struct pair { void *virt; unsigned long other; };
typedef struct pair (*vaddr_fn)(unsigned int mode, unsigned long clean);
typedef unsigned int (*size_fn)(const void *block);

static u8 *out;
static size_t out_len;
static struct dentry *dir;
static struct debugfs_blob_wrapper blob;

/* address of a kernel function by name, through the kprobe lookup (kallsyms_lookup_name is not exported) */
static void *lookup(const char *name)
{
	struct kprobe kp = { .symbol_name = name };
	void *a;

	if (register_kprobe(&kp))
		return NULL;
	a = kp.addr;
	unregister_kprobe(&kp);
	return a;
}

static int __init b6wftab_init(void)
{
	vaddr_fn vaddr = (vaddr_fn)lookup("get_mode_virt_address");
	size_fn dsize = (size_fn)lookup("get_mode_data_size");
	size_t cap = 0, pos = 0;
	unsigned int i, c, pass;

	if (!vaddr || !dsize)
		return -ENOENT;
	for (pass = 0; pass < 2; pass++) {
		for (i = 0; i < ARRAY_SIZE(modes); i++)
			for (c = 0; c < 2; c++) {
				struct pair p = vaddr(modes[i], c);
				unsigned int n;
				u32 h[4];

				if (!p.virt || !(is_vmalloc_addr(p.virt) || virt_addr_valid(p.virt)))
					continue;
				n = dsize(p.virt);
				if (!n || n > MAX_BLOCK)
					continue;
				if (!pass) {
					cap += 16 + n;
					continue;
				}
				if (pos + 16 + n > cap)
					continue;
				memcpy(h, "B6WT", 4);
				h[1] = modes[i];
				h[2] = c;
				h[3] = n;
				memcpy(out + pos, h, 16);
				memcpy(out + pos + 16, p.virt, n);
				pos += 16 + n;
			}
		if (!pass) {
			out = vmalloc(cap ? cap : 1);
			if (!out)
				return -ENOMEM;
		}
	}
	out_len = pos;
	blob.data = out;
	blob.size = out_len;
	dir = debugfs_create_dir("b6wftab", NULL);
	debugfs_create_blob("tables", 0400, dir, &blob);
	pr_info("b6wftab: %zu bytes\n", out_len);
	return 0;
}

static void __exit b6wftab_exit(void)
{
	debugfs_remove_recursive(dir);
	vfree(out);
}

module_init(b6wftab_init);
module_exit(b6wftab_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("read-only dump of the stock e-ink driver's waveform tables");
