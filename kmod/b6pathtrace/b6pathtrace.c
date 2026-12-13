// SPDX-License-Identifier: GPL-2.0
/*
 * b6pathtrace: read-only call-path trace of the stock e-ink driver (stock kernel 4.19, V1). kprobes on the
 * driver's mode/dither/index/clean functions (list below, generated from the decompiled function list) log
 * the order of calls with the first two arguments, so each Bigme mode's code path on the B6 is known
 * (docs/eink-driver.md "Stock mode pipeline"). Only observes: the handlers read registers and return 0.
 * Per update (eink_pre_process starts one) each function logs at most PER_UPDATE calls; every call counts.
 * debugfs b6pathtrace/log (text: ns, function, x0, x1, hits), b6pathtrace/reset (write anything).
 */
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/kprobes.h>
#include <linux/debugfs.h>
#include <linux/seq_file.h>
#include <linux/vmalloc.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/timekeeping.h>

static const char *const fn_names[] = {
	"__add_image_to_collision_list",
	"backup_update_meta",
	"calc_dc_for_a2",
	"calc_dc_for_du",
	"__calc_wavedata_4bit_16data",
	"__calc_wavedata_4bit_8data",
	"calc_wavedata_single",
	"calc_wavedata_thread0",
	"calc_wavedata_thread1",
	"calc_wavedata_thread2",
	"clean_wavedata_buffer",
	"construct_index_for_step",
	"convert_8bit_to_4bit_for_regal",
	"copy_auto_clean_index",
	"create_auto_clean_data",
	"create_auto_clean_data_4bit",
	"create_auto_clean_du3_data",
	"create_glx16_data",
	"disp_get_eink_disable_glx16",
	"dithering_Y8_to_Y1",
	"dither_process",
	"do_effect_process",
	"dump_collision_flag",
	"__dump_collision_list",
	"eink_clean_a2_mp_init",
	"eink_clean_a2_read",
	"eink_clean_a2_write",
	"eink_clean_thread0",
	"eink_clean_thread1",
	"eink_clean_thread2",
	"eink_clean_thread3",
	"eink_clean_thread4",
	"eink_dc_balance_read",
	"eink_dc_balance_write",
	"eink_get_global_dither",
	"eink_global_dither_read",
	"eink_global_dither_write",
	"eink_new_process",
	"eink_pixel_process_thread",
	"eink_pre_process",
	"eink_regal_process",
	"eink_regal_verify",
	"eink_set_global_clean_counter",
	"eink_set_global_dither",
	"err_dither_final",
	"get_clean_a2_mode",
	"__get_current_image_from_collision_list",
	"get_dc_balance_threadhold",
	"get_default_dither_type",
	"get_dither_mp_flag",
	"get_valid_Q_from_index",
	"get_waveform_data",
	"init_dc_info",
	"is_auto_clean_enable",
	"is_clean_mode",
	"is_collision_all_zero",
	"__is_collision_list_empty",
	"is_regal_support",
	"is_support_4bit_mode",
	"is_support_anti_alias",
	"is_support_auto_clean",
	"is_support_auto_clean_v4",
	"is_support_eink_AIE",
	"__is_support_gcc",
	"is_support_hyper_mode",
	"merge_area",
	"merge_mode",
	"need_dither_again",
	"new_process_calc_index_for_overlap_part_for_du_4bit",
	"new_process_calc_index_for_overlap_part_for_du_5bit",
	"__queue_image",
	"rect_merge_check",
	"remap_eink_mode",
	"__remove_image_from_collision_list",
	"restore_regal_index",
	"set_clean_a2_mode",
	"set_dc_balance_threadhold",
	"set_dither_mp_flag",
	"set_eink_dither_mp",
	"soft_pipe_get_collision_relationship",
	"sw_calc_clean_a2_core_func",
	"sw_calc_clean_a2_neon",
	"sw_calc_clean_a2_xrapid",
	"sw_calc_clean_core_func",
	"sw_calc_clean_core_func_v4",
	"sw_calc_clean_core_func_v4_4bit",
	"sw_calc_clean_core_func_v4_fast",
	"sw_calc_clean_core_func_v4_fast_4bit",
	"sw_calc_clean_du3_core_func",
	"sw_calc_clean_du3_index_core_func",
	"sw_calc_clean_du_core_func",
	"sw_calc_clean_du_slow_5bit",
	"sw_calc_clean_input_mode_b",
	"sw_calc_clean_mode_core_func",
	"sw_calc_clean_mode_mp",
	"sw_calc_clean_xrapid_mode_v4",
	"sw_calc_clean_xrapid_mode_v4_4bit",
	"sw_calc_clean_xrapid_mode_v4_fast",
	"sw_calc_glx16_mode",
	"sw_calc_index",
	"sw_calc_index_for_5bit_neon",
	"sw_calc_index_for_5bit_test_neon",
	"sw_calc_index_for_no_overlap_part_4bit",
	"sw_calc_index_for_no_overlap_part_5bit",
	"sw_calc_index_for_overlap_part_4bit",
	"sw_calc_index_for_overlap_part_5bit",
	"sw_calc_regular_index_4bit",
	"sw_calc_regular_index_5bit",
	"sw_continue_calc_clean_a2",
	"switch_index_bit_type",
	"sw_xrapid_4bit",
	"sw_xrapid_4bit_af",
	"sw_xrapid_4bit_af_clr",
	"sw_xrapid_4bit_clr",
	"sw_xrapid_fast_4bit",
	"sw_xrapid_fast_4bit_af",
	"sw_xrapid_fast_4bit_af_clr",
	"sw_xrapid_fast_4bit_clr",
	"sync_last_index_buffer",
	"trace_dc_balance",
	"try_to_merge_image",
	"__update_collision_state",
	"update_dc_balance_neon",
	"xrz_eink_regal_process",
	"xrz_regal_pre_process_neon"
};
#define NFN ARRAY_SIZE(fn_names)
#define NEV 65536
#define PER_UPDATE 16

struct ev { u64 ns; u64 a0, a1; u32 fn, hit; };
static struct ev *evs;
static unsigned int ev_n;
static unsigned int hits[NFN], upd_hits[NFN];
static DEFINE_SPINLOCK(lock);
static struct kprobe *kps;
static unsigned int start_fn = ~0u;

static int pre(struct kprobe *p, struct pt_regs *r)
{
	unsigned int i = p - kps, j;
	unsigned long fl;

	spin_lock_irqsave(&lock, fl);
	if (i == start_fn)
		for (j = 0; j < NFN; j++)
			upd_hits[j] = 0;
	hits[i]++;
	if (upd_hits[i]++ < PER_UPDATE) {
		struct ev *e = &evs[ev_n % NEV];

		e->ns = ktime_get_ns();
		e->a0 = r->regs[0];
		e->a1 = r->regs[1];
		e->fn = i;
		e->hit = hits[i];
		ev_n++;
	}
	spin_unlock_irqrestore(&lock, fl);
	return 0;
}

static int log_show(struct seq_file *m, void *v)
{
	unsigned int i, n, first;
	unsigned long fl;

	spin_lock_irqsave(&lock, fl);
	n = ev_n;
	spin_unlock_irqrestore(&lock, fl);
	first = n > NEV ? n - NEV : 0;
	for (i = first; i < n; i++) {
		struct ev *e = &evs[i % NEV];

		seq_printf(m, "%llu %s %llx %llx %u\n", e->ns, fn_names[e->fn], e->a0, e->a1, e->hit);
	}
	for (i = 0; i < NFN; i++)
		if (hits[i])
			seq_printf(m, "# hits %s %u\n", fn_names[i], hits[i]);
	return 0;
}

static int log_open(struct inode *i, struct file *f) { return single_open(f, log_show, NULL); }
static const struct file_operations log_fops = {
	.open = log_open, .read = seq_read, .llseek = seq_lseek, .release = single_release,
};

static ssize_t reset_write(struct file *f, const char __user *b, size_t n, loff_t *o)
{
	unsigned long fl;

	spin_lock_irqsave(&lock, fl);
	ev_n = 0;
	memset(hits, 0, sizeof(hits));
	memset(upd_hits, 0, sizeof(upd_hits));
	spin_unlock_irqrestore(&lock, fl);
	return n;
}
static const struct file_operations reset_fops = { .write = reset_write };

static struct dentry *dir;

static int __init pt_init(void)
{
	unsigned int i, ok = 0;

	evs = vzalloc(sizeof(*evs) * NEV);
	kps = kcalloc(NFN, sizeof(*kps), GFP_KERNEL);
	if (!evs || !kps) {
		vfree(evs);
		kfree(kps);
		return -ENOMEM;
	}
	for (i = 0; i < NFN; i++) {
		if (!strcmp(fn_names[i], "eink_pre_process"))
			start_fn = i;
		kps[i].symbol_name = fn_names[i];
		kps[i].pre_handler = pre;
		if (register_kprobe(&kps[i])) {
			pr_info("b6pathtrace: no probe on %s\n", fn_names[i]);
			kps[i].addr = NULL;
		} else {
			ok++;
		}
	}
	dir = debugfs_create_dir("b6pathtrace", NULL);
	debugfs_create_file("log", 0400, dir, NULL, &log_fops);
	debugfs_create_file("reset", 0200, dir, NULL, &reset_fops);
	pr_info("b6pathtrace: %u of %zu probes\n", ok, NFN);
	return 0;
}

static void __exit pt_exit(void)
{
	unsigned int i;

	debugfs_remove_recursive(dir);
	for (i = 0; i < NFN; i++)
		if (kps[i].addr)
			unregister_kprobe(&kps[i]);
	kfree(kps);
	vfree(evs);
}

module_init(pt_init);
module_exit(pt_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("read-only call-path trace of the stock e-ink driver");
