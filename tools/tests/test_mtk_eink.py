#!/usr/bin/env python3
"""Self-test for step E2a (docs/m4-display-safety.md "E2 review and plan"): static checks of the e-ink CRTC in
mediatek-drm (mainline/patches/0015-drm-mediatek-eink-crtc.patch), the engine (mainline/drivers/mtk_eink.c), the
panel driver (panel-b6-eink.c), the b6-epd-pmic in-kernel interface, the DT panel node and the E2a config
(power stub: rails off by construction, fault injection only in such builds). The engine's rules and frames are
checked on the host by test_b6e2.py; the generator by test_eink_core.py."""
import os
import re

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", ".."))
PATCH = os.path.join(ROOT, "mainline", "patches", "0015-drm-mediatek-eink-crtc.patch")
DRV = os.path.join(ROOT, "mainline", "drivers")
CONFIG = os.path.join(ROOT, "mainline", "b6.config")
DTS = os.path.join(ROOT, "mainline", "dts", "mt6765-bigme-b6.dts")


def body(src, name):
    """Text of the C function `name` (from its definition line to the closing brace in column 0)."""
    m = re.search(r"^[a-z].*\b%s\([^;{]*?\)\n\{\n" % re.escape(name), src, re.M)
    assert m, name
    end = src.index("\n}\n", m.end())
    return src[m.end():end]


def nocomment(src):
    return re.sub(r"/\*.*?\*/", "", src, flags=re.S)


def check_patch():
    patch = open(PATCH).read()
    added = "\n".join(l[1:] for l in patch.splitlines() if l.startswith("+") and not l.startswith("+++"))
    new = "\n".join(l[1:] for l in patch.splitlines() if l[:1] in ("+", " ") and not l.startswith("+++"))
    # attach refuses CRTCs that do not write plane registers in the vblank IRQ
    att = body(added, "mtk_crtc_eink_attach")
    assert "shadow_register" in att and "cmdq_client.chan" in att and "-EOPNOTSUPP" in att
    assert "mtk_crtc->enabled" in att                                        # only before the first enable
    irq = body(added, "mtk_crtc_eink_irq")
    assert irq.startswith("\tstruct") and "spin_lock(&mtk_crtc->config_lock)" in irq
    assert "spin_unlock(&mtk_crtc->config_lock)" in irq and "planes[0]" in irq
    # user plane configs never reach the hardware on the e-ink CRTC
    assert re.search(r"if \(mtk_crtc->eink\)\n\t\treturn;", added)
    # hw_init: layer 0 from the engine, before (and instead of) the user plane loop
    hw = re.search(r"/\* e-ink: layer 0 belongs to the engine.*?return 0;\n\t\}\n\n\t/\* Initially configure all planes",
                   new, re.S)
    assert hw and "eink_ops->scanout" in hw.group(0)
    # mode: the user mode is checked/replaced by the engine; the pipeline runs adjusted_mode on the e-ink CRTC
    assert "eink_ops->mode_fixup(mtk_crtc->eink_ctx, mode, adjusted_mode)" in added
    assert "&crtc->state->adjusted_mode : &crtc->mode" in added
    # disable: the engine stops (power off) before the plane state is cleared and the hardware stops
    # (scanout restarted and further pauses refused first: the vblank wait of the disable needs it)
    assert re.search(r"mtk_crtc->eink_stopping = true;\n\t\tmtk_crtc_eink_resume_locked\(mtk_crtc\);\n"
                     r"\t\tmutex_unlock\(&mtk_crtc->eink_scan_lock\);\n\t\tmtk_crtc->eink_ops->disable\(mtk_crtc->eink_ctx\);"
                     r"\n\t\}\n\n\t/\* Set all pending plane state to disabled", new)
    # scanout pause: never with a commit waiting for its vblank, being disabled, or without the engine's consent;
    # DSI leaves video mode (frame done) before RDMA stops; a failed DSI stop restarts video mode
    pz = body(added, "mtk_crtc_eink_pause")
    for need in ("mtk_crtc->eink_stopping", "!mtk_crtc->enabled", "READ_ONCE(mtk_crtc->event)",
                 "READ_ONCE(mtk_crtc->pending_needs_vblank)", "eink_ops->may_pause(mtk_crtc->eink_ctx)",
                 "mutex_lock(&mtk_crtc->eink_scan_lock)", "mutex_unlock(&mtk_crtc->eink_scan_lock)"):
        assert need in pz, need
    assert pz.index("mtk_dsi_ddp_pause(dsi->dev, depth)") < pz.index("mtk_ddp_comp_stop(mtk_crtc->ddp_comp[0])")
    assert "mtk_dsi_ddp_pause(dsi->dev, 0);\t/* VM_DONE missed" in pz
    rs = body(added, "mtk_crtc_eink_resume_locked")
    assert rs.index("mtk_ddp_comp_start") < rs.index("mtk_dsi_ddp_pause(dsi->dev, 0)") < rs.index("resumed(")
    # every commit restarts the scanout before its vblank event is armed; the engine's commit hook inside the lock
    i = new.index("/* scanout runs before the commit's vblank event is armed")
    fl = new[i - 80:new.index("\n}\n", i)]                  # rest of mtk_crtc_atomic_flush
    assert fl.index("mutex_lock(&mtk_crtc->eink_scan_lock)") < fl.index("mtk_crtc_eink_resume_locked") < \
        fl.index("mtk_crtc_update_config") < fl.index("eink_ops->commit") < fl.index("mutex_unlock(&mtk_crtc->eink_scan_lock)")
    dp = body(added, "mtk_dsi_ddp_pause")
    assert "mtk_dsi_stop(dsi);\n\t\tr = mtk_dsi_switch_to_cmd_mode(dsi, VM_DONE_INT_FLAG, 500);" in dp
    assert dp.rstrip().endswith("mtk_dsi_set_mode(dsi);\n\tmtk_dsi_start(dsi);\n\treturn 0;")
    assert "(depth && !dsi->enabled)" in dp and "!dsi->refcount" in dp and dp.count("dsi->refcount = rc;") == 2
    assert "mtk_crtc->eink_ops->plane_check" in added and "-ENODEV" in added
    # e-ink plane: R8 / XRGB8888 only, one primary plane, only CRTC 0
    assert "mtk_eink_formats[] = { DRM_FORMAT_R8, DRM_FORMAT_XRGB8888 }" in added
    assert "IS_ENABLED(CONFIG_DRM_MEDIATEK_EINK) && crtc_i == 0" in added
    # plane properties: full refresh is one-shot
    assert "state->eink_full = false;" in added
    # Kconfig: engine needs the PMIC built in; faults never with the power path
    assert re.search(r"config DRM_MEDIATEK_EINK\n.*?depends on DRM_MEDIATEK=y && B6_EPD_PMIC=y", added, re.S)
    assert re.search(r"config DRM_MEDIATEK_EINK_FAULTS\n.*?depends on DRM_MEDIATEK_EINK && !B6_EPD_PMIC_POWER",
                     added, re.S)
    assert "mediatek-drm-$(CONFIG_DRM_MEDIATEK_EINK) += mtk_eink.o eink_core.o" in added
    assert "dev_warn(drm->dev, \"e-ink engine" in added and "mtk_eink_fini(drm);" in added


def check_engine():
    src = open(os.path.join(DRV, "mtk_eink.c")).read()
    code = nocomment(src)
    # scanout pause: consent only with nothing running, pending or shown; rails only after the restarted scanout
    mp = body(code, "eink_may_pause")
    for need in ("mutex_is_locked(&e->run_lock)", "!e->pend", "!e->busy", "e->state == S_IDLE", "e->shown == RING",
                 "!e->stopping", "e->enabled"):
        assert need in mp, need
    sr = body(code, "eink_scan_ready")
    assert "READ_ONCE(e->deep_paused) && !READ_ONCE(e->deep_rails)" in sr and "e->deep_rails = " not in code
    assert "e->pause_depth = 1;" in code
    assert "mtk_crtc_eink_paused(e->crtc)" in sr and "from + RESUME_VBL" in sr and "-ETIMEDOUT" in sr
    assert re.search(r"#define RESUME_VBL\t2\b", code) and re.search(r"#define PAUSE_MS\t1000\b", code)
    po = body(code, "eink_job_power_on")
    assert po.startswith("\tint r = eink_scan_ready(e);") and po.index("return r;") < po.index("eink_power_on(")
    assert "cancel_delayed_work_sync(&e->pause_work);" in body(code, "eink_disable").split("WRITE_ONCE")[0]
    # no direct hardware access; the panel power only through b6-epd-pmic's in-kernel interface
    for bad in ("i2c", "gpio", "regulator", "writel", "readl", "ioremap", "b6epd", "tps65185"):
        assert bad not in code.lower(), bad
    assert set(re.findall(r"b6_epd_\w+", code)) == {"b6_epd_temperature", "b6_epd_power_on", "b6_epd_power_off",
                                                   "b6_epd_status", "b6_epd_power_extend", "b6_epd_rails", "b6_epd_ready"}
    # rail status of the drive in the report and the log; the range of an update is always the range of the
    # temperature read (the test switch "colder" for the tables of a colder range is gone since 2026-12-21,
    # docs/eink-engine.md "Test switch b6eink/colder"); both range decisions go through eink_range
    assert "j->rails = eink_power_rails();" in code and "rails 0x%x" in code and '", rails fault"' in code
    assert "return eink_temp_range(&e->wf, temp);" in body(code, "eink_range")
    assert len(re.findall(r"eink_temp_range\(", code)) == 1 and len(re.findall(r"eink_range\(e, ", code)) == 2
    assert "e->colder" not in code and '"colder"' not in code and "COLDER_MAX" not in code
    # update trace (debugfs b6eink/trace): read-only bookkeeping, filled from the generated frame copy (the
    # scanout buffers are never read back), one entry per streamed update
    assert 'debugfs_create_file("trace", 0400' in code and "struct eink_trace" in code
    fill = code[code.index("static void eink_fill("):code.index("static int eink_stream(")]
    assert "e->frames[set][f]" in fill and "tr_black[f]" in fill and "= e->buf[" not in fill
    assert "e->t_enable = ktime_get()" in code and "drain waited" in code
    # empty updates are not streamed: decided from the tables and the index as the frame generator uses them
    # (tab[idx & 1023] & 3), before any power on; a prepared empty update is never chained
    emp = code[code.index("static u32 eink_job_driven("):code.index("static int eink_gen_job(")]
    assert "& (EINK_TAB - 1);" in emp and "test_bit(v, nz)" in emp and "j->tabs[(size_t)f * EINK_TAB + v] & 3" in emp
    # ... and a follow-up pass that would drive only a few pixels (the dither's re-decided greys); never a
    # job's first pass
    assert "(!j->driven || (j->driven <= SMALL_PX_MAX && j->stock && j->sj.pass > 1))" in code
    assert "#define SMALL_PX_MAX\t32" in code
    assert "eink_align(j->area)" in emp and "min(a.b + 1, EINK_LH - 1)" in emp
    upd = code[code.index("static void eink_update(struct mtk_eink *e)\n{"):code.index("static int eink_worker(")]
    assert upd.index("j->empty") < upd.index("eink_job_power_on(e, j)") and "!nx->empty && chain < CHAIN_MAX" in upd
    assert upd.count("REP_SKIPPED") == 2 and "module_param(skip_empty, bool, 0644)" in code
    # the output chain stays on RAILS_DOWN_MS after the rails were switched off (stock: bridge powered meanwhile)
    drain = code[code.index("static void eink_drain(void *ctx)"):code.index("static void eink_disable(void *ctx)")]
    assert "RAILS_DOWN_MS - d" in drain and "#define RAILS_DOWN_MS\t120" in code
    # panel temperature = min(PMIC NTC, battery) as stock: both range decisions use it, after the 0..50 C check of
    # the PMIC reading; the two functions are compiled for the host and run (battery_temp_model)
    assert len(re.findall(r"eink_panel_temp\(e, ", code)) == 2 and "pmic %d battery %d" in code
    prep = code[code.index("r = b6_epd_temperature(&j->temp);"):]
    assert prep.index("j->temp > TEMP_MAX") < prep.index("j->temp = eink_panel_temp(e, j->temp_pmic, &j->temp_bat);") < \
        prep.index("eink_range(e, j->temp)")
    assert po.index("pmic_on = temp_on;") < po.index("temp_on = eink_panel_temp(e, pmic_on, &j->temp_bat);") < \
        po.index("eink_range(e, temp_on)") and "int temp_on = j->temp_pmic" in po
    assert "power_supply_put(e->bat);" in code
    battery_temp_model(code)
    assert re.search(r"#if IS_ENABLED\(CONFIG_DRM_MEDIATEK_EINK_FAULTS\) && IS_ENABLED\(CONFIG_B6_EPD_PMIC_POWER\)\n"
                     r"#error", code)
    on, off = body(code, "eink_power_on"), body(code, "eink_power_off")
    assert re.search(r"#if IS_ENABLED\(CONFIG_B6_EPD_PMIC_POWER\)\n\treturn b6_epd_power_on\(window_ms, temp\);\n#else", on)
    assert "b6_epd_power_off();" in off
    for f in re.findall(r"^[a-z].*\b(\w+)\(.*\)\n\{", code, re.M):
        if f not in ("eink_power_on", "eink_power_off", "eink_power_extend", "eink_power_status"):
            b = body(code, f)
            assert "b6_epd_power" not in b, f                                 # one place each
    # vblank IRQ: no copies, allocations, sleeping or hashing; underrun -> idle frame
    vb = body(code, "eink_vblank")
    for bad in ("memcpy", "memset", "vmalloc", "kmalloc", "fnv", "eink_frame", "mutex", "msleep", "wait_event",
                "irqsave"):
        assert bad not in vb, "IRQ path uses " + bad
    assert "e->state = S_ABORT" in vb and "e->underruns++" in vb and "b = RING" in vb
    # scanout buffers: written only (memcpy destination), never read back
    assert re.findall(r"e->buf\[[^\]]*\]", code) and all(
        m in ("e->buf[b]", "e->buf[i]", "e->buf[RING]") for m in re.findall(r"e->buf\[[^\]]*\]", code))
    # only the rows with drive bytes are built and copied (2026-12-27; check_gen_box runs the same rules): of this frame
    # and of the one the buffer held; whole frames until every buffer held one
    fb = body(code, "eink_fill")
    assert ("if (e->buf_ok[b])\n\t\tmemcpy(e->buf[b] + eink_rows_off(rows), e->frames[set][f] + eink_rows_off(rows), "
            "eink_rows_len(rows));\n\telse\n\t\tmemcpy(e->buf[b], e->frames[set][f], EINK_FRAME_SIZE);\n\t"
            "e->buf_rows[b] = e->set_rows[set];\n\te->buf_ok[b] = true;\n\twmb();") in fb
    assert "int b = f % RING;" in fb and "rows = eink_rows_union(e->buf_rows[b], e->set_rows[set]);" in fb
    assert len(re.findall(r"e->buf\[(?!RING\])", code)) == code.count("e->buf[i]") + 2      # no other writer
    gt = body(code, "eink_gen_thread")
    assert gt.index("*had = eink_rows_union(*had, now);") < gt.index("&e->job_area, had->t, had->b + 1);") < gt.index("*had = now;")
    assert "e->set_rows[set] = eink_area_rows(&area);" in body(code, "eink_generate")
    assert re.search(r"eink_frame_init\(e->frames\[set\]\[f\], e->ctrl\);\s*e->frame_rows\[set\]\[f\] = EINK_ROWS_NONE;", code)
    assert "fnv64_add(fnv, e->frames[j->set][f]" in code
    # ring: buffer of frame f reused only when frame f - 1 is latched (E0 rule)
    assert "irq_get(e, &e->latched) >= f)" in body(code, "eink_stream")
    assert re.search(r"#define WDOG_MS\s+25\b", code) and "msecs_to_jiffies(WDOG_MS)" in code
    # watchdog = no vblank for WDOG_MS: the timeout restarts on every handled vblank (E2a run 1)
    w = code[code.index("#define eink_wait"):code.index("__r; })")]
    assert "irq_vblanks(e) != __v" in w and "for (;;)" in w and "!__t && irq_vblanks(e) == __v" in w
    assert "drm_mode_set_crtcinfo(adj, 0);" in body(code, "eink_mode_fixup")
    # H5: the power on's own temperature reading decides; range changed -> rails off, regenerate once
    po = body(code, "eink_job_power_on")
    assert "r = eink_power_on(e, window, &temp_on);" in po and "if (ti_on == j->ti || abs(temp_on - j->temp) <= TEMP_TOL)\n\t\t\treturn 0;\n\t\teink_power_off(e);" in po
    assert re.search(r"#define TEMP_TOL\s+2\b", code)
    assert "if (attempt) {" in po and po.index("eink_power_off(e);\n\t\t\treturn r;") < po.index("ti_on =")
    assert re.search(r"if \(r\) \{\n\t+snprintf\(j->why, sizeof\(j->why\), \"power on failed[^;]*;\n\t+eink_power_off\(e\);", po)
    assert "min_t(u32, (u32)j->n * FRAME_US / 1000 + WINDOW_MARGIN_MS, WINDOW_MAX_MS)" in po
    assert re.search(r"#define WINDOW_MAX_MS\s+2000\b", code)
    # one update: frames generated and hashed before power on; power off right after streaming unless chained
    up = body(code, "eink_update")
    assert up.index("eink_take(") < up.index("eink_gen_job(") < up.index("eink_job_power_on(") < up.index("eink_stream(")
    assert re.search(r"if \(!chained\)\n\t+eink_power_off\(e\);", up)
    assert up.index("eink_stream(") < up.index("if (!chained)") < up.index("eink_report(e, j, r, REP_STREAMED)")
    # first update INIT full at range 13; failed/refused updates make the area unknown -> GC16
    tk = body(code, "eink_take")
    assert re.search(r"if \(!e->known\) \{[^}]*j->wf = WF_INIT;", tk) and re.search(r"#define INIT_RANGE\s+13\b", code)
    assert "j->ti = j->wf == WF_INIT && !j->stock ? INIT_RANGE : eink_range(e, j->temp);" in tk
    assert "j->temp < TEMP_MIN || j->temp > TEMP_MAX" in tk and "n > MAX_FRAMES" in body(code, "eink_job_table")
    assert tk.index("if (!e->hw_ok)") < tk.index("b6_epd_temperature(") < tk.index("eink_index(")
    assert tk.index("b6_epd_temperature(") < tk.index("eink_stock_pass_mt(")
    assert "mark_unknown(e, j->area)" in tk.split("refused:")[1]
    # stock jobs: never the first update nor over unknown content (the waveform path forces INIT / GC16 there);
    # a refused or failed pass ends the job; merge only with known content; drain finishes the passes, bounded
    assert re.search(r"if \(stock_new && \(!e->known \|\| \(e->unk_valid && rect_overlap\(j->area, e->unk\)\)\)\) \{"
                     r"\n\t+e->sj_active = false;", tk)
    assert "if (e->pend && e->pend_stock && e->known && !e->unk_valid) {" in tk
    # a pending flash (stock INIT/GC16 or waveform GC16/INIT) is not replaced by a later non-flash request
    # (GC16 + 3 EXTREME within 0.4 s left a ghost, 2026-12-13); the flag is taken before pend_wf changes
    cm = nocomment(body(code, "eink_commit"))
    sf = body(code, "stock_flash")
    assert "m == 0x01 || m == 0x04 || m == 0xb0" in sf and "return v &&" in sf
    assert "(!e->pend_stock && (e->pend_wf == WF_GC16 || e->pend_wf == WF_INIT))" in cm
    assert cm.index("bool flash_pending") < cm.index("e->pend_wf = e->pend &&")
    assert ("if (!(flash_pending && (!stock_flash(stock) ||\n\t\t\t\t\t((e->pend_stock & STOCK_FLASH) && "
            "!(stock & STOCK_FLASH)))))\n\t\t\te->pend_stock = stock;") in cm
    # flash-then-mode as one request (bit 20): the flash is the job taken, the mode stays pending for the same
    # area (two commits lost the mode pass behind a waiting flash); only with a mode that is not itself a flash
    assert re.search(r"#define STOCK_FLASH\s+BIT_ULL\(20\)", code) and re.search(r"#define STOCK_DITHER\s+BIT_ULL\(21\)", code)
    assert "(0x30fffULL | STOCK_FLASH | STOCK_DITHER | STOCK_KEEP | STOCK_CHANGED)" in code
    # bit 22 alone = the commit shows nothing (the enabling commit after a sleep): only while the whole panel content
    # is known and no full refresh is asked; else the whole plane on the waveform path, as without the flag
    assert re.search(r"#define STOCK_KEEP\s+BIT_ULL\(22\)", code)
    assert "(ms->eink_stock & STOCK_KEEP) && ms->eink_stock != STOCK_KEEP" in body(code, "eink_plane_check")
    keep = cm[cm.index("if (stock & STOCK_KEEP) {"):]
    assert keep.index("if (e->known && !e->unk_valid && !fullref) {") < keep.index("mutex_unlock(&e->img_lock);") < \
        keep.index("return;") < keep.index("stock = 0;") < keep.index("eink_copy(")
    assert cm.index("mutex_lock(&e->img_lock);") < cm.index("if (stock & STOCK_KEEP) {")
    # bit 23 alone, waveform gc16 or du = only pixels whose source value changed are driven (the clock on the sleep
    # screen): target = last where the source is unchanged; only over a finished, known image, never joined
    assert re.search(r"#define STOCK_CHANGED\s+BIT_ULL\(23\)", code)
    assert ("(ms->eink_stock & STOCK_CHANGED) && (ms->eink_stock != STOCK_CHANGED ||\n\t\t\t\t\t\t "
            "(ms->eink_waveform != WF_GC16 && ms->eink_waveform != WF_DU))") in body(code, "eink_plane_check")
    assert ("changed = (stock & STOCK_CHANGED) && e->known && !e->unk_valid && !e->pend && !e->sj_active && "
            "!fullref;\n\tstock &= ~STOCK_CHANGED;") in cm
    assert cm.index("changed = (stock") < cm.index("eink_changed_begin(e, area);") < cm.index("eink_copy(") < \
        cm.index("e->pend_changed = changed;") < cm.index("eink_changed_end(e, area);") < cm.rindex("mutex_unlock(")
    assert "e->tgt[i] = e->tgt[i] == e->cur[i] ? e->last[i] : e->cur[i];" in body(code, "eink_changed_end")
    assert tk.index("changed = e->pend_changed && !j->stock;") < tk.index("changed &= !j->forced;") < \
        tk.index("j->slot = changed && j->wf == WF_GC16 ? EINK_GC16_LOCAL : wf_slot[j->wf];")
    assert "kept %u" in code
    assert "return v & STOCK_FLASH ? STOCK_GC16 : v;" in body(code, "stock_stage")
    tp = body(code, "take_pending")
    assert "j->stock = (u32)stock_stage(e->pend_stock);" in tp and "e->pend_stock &= ~STOCK_FLASH;" in tp
    assert tp.index("if (e->pend_stock & STOCK_FLASH) {") < tp.index("e->pend_stock &= ~STOCK_FLASH;") < tp.index("return;")
    assert ("(ms->eink_stock & STOCK_FLASH) && (!(ms->eink_stock & 0xff) || stock_flash(ms->eink_stock & ~STOCK_FLASH))"
            in body(code, "eink_plane_check"))
    # a waveform-path update also becomes the stock engine's new image (HD/Default/Video read it for the whole
    # layer: stale, the sleep screen came back at the next partial HD update after a wake)
    assert re.search(r"const u8 \*img = changed \? e->tgt : e->cur;\s*eink_index\(e->idx, e->last, img, &j->area\);\s*"
                     r"eink_stock_external\(&e->stock, img, &j->area\);", code)
    # a GC16 with its own dither (bit 21; the stock rule gives a GC16 the last job's dither)
    assert "q->own_dither = !!(v & STOCK_DITHER);" in body(code, "stock_req")
    sc = open(os.path.join(ROOT, "mainline/eink/eink_stock.c")).read()
    assert "if (m == EINK_M_GC16 && s->last_dither && !r->own_dither)\n\t\td = s->last_dither;" in sc
    assert cm.count("e->pend_stock = stock;") == 1
    assert "if (j->stock)\n\t\te->sj_active = false;" in tk.split("refused:")[1]
    assert "e->sj_active = false;" in body(code, "eink_report") and "e->sj_active = false;" in body(code, "prep_requeue")
    # The queue is finished before the output goes off (drain op, called from the commit tail before the bridge
    # chain is disabled), bounded; eink_disable drives nothing: until 2026-12-18 it ran the pending updates with
    # the panel, the ICN6211 and the DSI already off (rails on, no data: the half-drawn sleep screen)
    dr, di = body(code, "eink_drain"), body(code, "eink_disable")
    assert "n < DRAIN_MAX" in dr and re.search(r"#define DRAIN_MAX\s+10\b", code) and "eink_update(e);" in dr
    assert "eink_update(" not in di and "eink_stream(" not in di and "eink_power_off(e);" in di
    assert di.index("e->stopping = true;") < di.index("eink_power_off(e);")
    assert "if (e->sj_active && e->known)\n\t\tmark_unknown(e, e->sj.frame);" in di
    assert ".drain = eink_drain," in code
    p15 = open(os.path.join(ROOT, "mainline/patches/0015-drm-mediatek-eink-crtc.patch")).read()
    assert "+\tmtk_crtc_eink_drain(state);\n+\tdrm_atomic_helper_commit_tail_rpm(state);" in p15
    assert "+\t.atomic_commit_tail = mtk_drm_atomic_commit_tail," in p15
    assert "+\t\tif (!old_state->active || !drm_atomic_crtc_needs_modeset(new_state))\n+\t\t\tcontinue;" in p15
    assert p15.index("mtk_crtc_eink_resume_locked(mtk_crtc);\n+\t\tmutex_unlock(&mtk_crtc->eink_scan_lock);\n"
                     "+\t\tmtk_crtc->eink_ops->drain(mtk_crtc->eink_ctx);") > 0
    # the frame hash (10 ms per frame) is a test aid: off unless debugfs hash = 1 (b6e2 sets it)
    assert "e->hash = true" not in code and 'put("hash", "1");' in open(os.path.join(ROOT, "initramfs/b6e2.c")).read()
    # commit copy in bands of rows (runs of COPY_BAND bytes in the rotated image)
    cp = body(code, "eink_copy")
    assert re.search(r"#define COPY_BAND\s+32\b", code) and "kvmalloc(COPY_BAND * SW * 4, GFP_KERNEL)" in code
    assert "u8 *d = e->cur + (size_t)(EINK_LH - 1 - (c->x1 + i)) * EINK_LW + by;" in cp
    assert "(ms->eink_stock & ~STOCK_MASK)" in body(code, "eink_plane_check")
    assert "!e->sj_active" in body(code, "eink_may_pause")
    rp = body(code, "eink_report")
    assert re.search(r"if \(j->indexed\) \{.*?if \(ok\) \{\n\t+e->known = true;.*?\} else \{\n\t+mark_unknown\(e, j->area\);", rp, re.S)
    # E4 chain: only after a successful stream, next job ready within CHAIN_WAIT_MS, at most CHAIN_MAX, not while
    # draining or with unknown panel content; the PMIC re-arms the window (checks PG / on-time) or rails off
    assert re.search(r"#define CHAIN_MAX\s+32\b", code) and re.search(r"#define CHAIN_WAIT_MS\s+12\b", code)
    assert "if (ok && next == 1 && !nr && !nx->empty && chain < CHAIN_MAX && !READ_ONCE(e->draining)) {" in up
    assert "chained = !eink_power_extend(e, nx->window);" in up
    assert "may_chain = e->known && !e->unk_valid && !READ_ONCE(e->draining);" in up
    # between the passes of one stock job (Video: 8) the next pass gets ~2 frame periods (safety doc: 1-2 frames)
    assert re.search(r"#define PASS_WAIT_MS\s+25\b", code)
    assert up.index("prep_open(e, !cur)") < up.index("eink_stream(") < up.index(
        "prep_close(e, j->stock && j->sj.pass < j->sj.passes ? PASS_WAIT_MS : CHAIN_WAIT_MS,")
    # dither type 2 only with its map (firmware b6/dither2.bin, permutation-checked)
    assert "== 2 && !((struct mtk_eink *)ctx)->dmap" in body(code, "eink_plane_check")
    dl = body(code, "eink_dither2_load")
    assert "fw->size == EINK_DITHER2_MAP" in dl and "cnt[v] == EINK_DITHER2_MAP / 256" in dl
    # panel data from the root file system, not from the boot image: loaded at the first modeset / plane check
    # (user space is up then), never at init; without it no modeset and no commit with a framebuffer
    fl = body(code, "eink_fw_load")
    assert "request_firmware_into_buf(&e->fw, EINK_FW_NAME, e->drm->dev, e->wfbuf, EINK_FW_MAX)" in fl
    # only with this reader's own VCOM confirmed and a waveform made for our panel type
    assert fl.index("b6_epd_ready()") < fl.index("eink_wf_parse(") < fl.index("eink_wf_panel(&e->wf, EINK_PANEL)") < fl.index(
        "WRITE_ONCE(e->fw_ok, true)")
    assert re.search(r'#define EINK_PANEL\s+"ED060KC6C1"', code)
    assert fl.index("eink_wf_parse(") < fl.index("eink_wf_check(") < fl.index("eink_dither2_load(e)") < fl.index(
        "WRITE_ONCE(e->fw_ok, true)")
    assert "request_firmware(" not in fl and re.search(r"#define EINK_FW_MAX\s+SZ_8M\b", code)
    ini = body(code, "mtk_eink_init")
    assert "request_firmware" not in ini and "eink_fw_load" not in ini and "eink_dither2_load" not in ini
    pc = body(code, "eink_plane_check")
    assert pc.index("if (!s->fb)") < pc.index("if (eink_fw_load(ctx))") < pc.index("->dmap")
    assert "if (eink_fw_load(e))\n\t\treturn false;" in body(code, "eink_mode_fixup")
    assert code.count("eink_fw_load(") == 3
    # no firmware-cache entry: a cached name is reloaded at every suspend
    assert "request_firmware_into_buf(&fw, EINK_DITHER2_NAME, e->drm->dev, map, EINK_DITHER2_MAP)" in dl
    assert "firmware_request_nowarn" not in dl and "request_firmware(" not in dl
    assert re.search(r"if \(!ok\) \{[^}]*prep_requeue\(e, nx\);", up)        # next was indexed on a failed target
    assert re.search(r"chain = 0;\n\t+if \(j->empty\) \{[^}]*\}\n\t+r = eink_job_power_on\(e, j\);", up)   # not chained: a fresh power on
    ex = body(code, "eink_power_extend")
    assert "return b6_epd_power_extend(window_ms);" in ex
    # one generation caller at a time: prep only while the worker streams (prep_open before, prep_close after)
    pt = body(code, "eink_prep_thread")
    assert "eink_take(e, j, e->prep_set)" in pt and "eink_gen_job(e, j)" in pt
    dis0 = body(code, "eink_disable")
    assert dis0.index("WRITE_ONCE(e->draining, true)") < dis0.index("mutex_lock(&e->run_lock)")
    # waveform drive values checked at load
    assert "eink_wf_check(&e->wf)" in body(code, "eink_fw_load")
    assert "upper_32_bits" in code
    # CRTC disable: waits for the running update, then powers off; vblank reference for the enabled time
    dis = body(code, "eink_disable")
    assert dis.index("mutex_lock(&e->run_lock)") < dis.index("eink_power_off(e)") < dis.index("drm_crtc_vblank_put")
    # E3 drain: the pending updates run in eink_drain (before the output goes off), under run_lock; the disable
    # only stops (under run_lock, vblank still referenced) and powers off
    drn = body(code, "eink_drain")
    assert drn.index("mutex_lock(&e->run_lock)") < drn.index("eink_update(e)") < drn.rindex("mutex_unlock(&e->run_lock)")
    assert (dis.index("mutex_lock(&e->run_lock)") < dis.index("e->stopping = true")
            < dis.index("eink_power_off(e)") < dis.index("mutex_unlock(&e->run_lock)"))
    en = body(code, "eink_enable")
    assert "drm_crtc_vblank_get" in en
    # H10: updates refused unless the CRTC runs the 432 x 1089 hardware timing; checked before temperature/power
    assert "adj->hdisplay == EINK_FW && adj->vdisplay == EINK_FH && adj->clock == e->hw.clock" in en
    # hardware init: layer 0 starts disabled (no layer before the CRTC is enabled)
    assert "st->pending.enable = false;" in body(code, "eink_scanout")
    # the worker holds run_lock for one update
    wk = body(code, "eink_worker")
    assert wk.index("mutex_lock(&e->run_lock)") < wk.index("eink_update(e)") < wk.index("mutex_unlock(&e->run_lock)")


def check_pmic_panel():
    pm = open(os.path.join(DRV, "b6-epd-pmic.c")).read()
    assert "#define B6EPD_UAPI\t(IS_ENABLED(CONFIG_B6_EPD_PMIC_POWER) && !IS_ENABLED(CONFIG_DRM_MEDIATEK_EINK))" in pm
    # ioctl interface only without the engine; exported power calls only with the power option
    m = pm.index("#ifdef CONFIG_B6_EPD_PMIC_POWER\n/*\n * The rails at the end of a drive")
    exp_on, uapi = pm.index("EXPORT_SYMBOL_GPL(b6_epd_power_on)"), pm.index("#if B6EPD_UAPI\n#define B6EPD_IOC_ON")
    end = pm.index("#endif /* CONFIG_B6_EPD_PMIC_POWER */")
    assert m < exp_on < uapi < end
    assert pm.index("EXPORT_SYMBOL_GPL(b6_epd_temperature)") > end            # temperature in any build
    probe = body(pm, "b6epd_probe")
    assert probe.index("hrtimer_setup") < probe.index("the_epd = e;") < probe.index("#if B6EPD_UAPI")
    assert "misc_register" in probe.split("#if B6EPD_UAPI", 1)[1].split("#elif", 1)[0]
    panel = nocomment(open(os.path.join(DRV, "panel-b6-eink.c")).read())
    for bad in ("gpio", "regulator", "i2c", "writel", "b6_epd"):
        assert bad not in panel.lower(), bad
    assert "p->hw.hdisplay != HW_W || p->hw.vdisplay != HW_H" in panel
    dts = open(DTS).read()
    assert re.search(r"eink-tcon \{\n\t\tcompatible = \"bigme,b6-eink-panel\";", dts)
    assert "clock-frequency = <45500000>" in dts and "hactive = <432>" in dts and "vactive = <1089>" in dts
    # GPIO72 feeds the ICN6211 and the touch controller: on from boot (touch waits for it), held by its two users
    # and off in a system sleep (not always-on: 2.8 mA of sleep current); the touch reset needs the startup delay
    reg = dts[dts.index("icn6211_vcc: regulator-icn6211-vcc {"):]
    reg = reg[:reg.index("};")]
    assert "gpio = <&pio 72 GPIO_ACTIVE_HIGH>;" in reg and "regulator-boot-on;" in reg
    assert "regulator-always-on;" not in reg and "startup-delay-us = <5000>;" in reg
    touch = dts[dts.index("touchscreen@38 {"):]
    assert "vcc-supply = <&icn6211_vcc>;" in touch[:touch.index("};")]
    bridge = dts[dts.index("bridge@2c {"):]
    assert "vdd1-supply = <&icn6211_vcc>;" in bridge[:bridge.index("chipone,init-table")]
    assert 'status = "disabled";\t/* TOUCH DIAGNOSTIC' not in dts   # the diagnostic image's change is not committed


def check_config():
    """Exactly one of two profiles: E2a (rails off, fault injection) or E2b (power path, no fault injection)."""
    cfg = open(CONFIG).read().splitlines()
    for want in ("CONFIG_DRM_MEDIATEK_EINK=y", "CONFIG_DRM_PANEL_B6_EINK=y", "CONFIG_B6_EPD_PMIC=y"):
        assert want in cfg, want
    e2a = "# CONFIG_B6_EPD_PMIC_POWER is not set" in cfg and "CONFIG_DRM_MEDIATEK_EINK_FAULTS=y" in cfg
    e2b = "CONFIG_B6_EPD_PMIC_POWER=y" in cfg and "# CONFIG_DRM_MEDIATEK_EINK_FAULTS is not set" in cfg
    assert e2a != e2b, "config is neither the E2a nor the E2b profile"
    assert not ("CONFIG_B6_EPD_PMIC_POWER=y" in cfg and "CONFIG_DRM_MEDIATEK_EINK_FAULTS=y" in cfg)


def battery_temp_model(code):
    """eink_bat_temp + eink_panel_temp from the driver, compiled with stubs: stock rule (min, truncated tenths,
    battery alone at PMIC 0), plausibility window, 10 s cache, lookup retried while the gauge is missing."""
    import shutil, subprocess, tempfile
    a = code.index("#define BAT_TEMP_MS")
    src = code[a:code.index("static int eink_power_on(")]
    assert "#define BAT_TEMP_MS\t10000\n" in src
    cc = shutil.which("cc") or shutil.which("gcc")
    if not cc:
        print("  (no host compiler: battery temperature model skipped)")
        return
    harness = r"""
#include <limits.h>
#include <stdbool.h>
#include <stdio.h>
#define TEMP_MIN 0
#define TEMP_MAX 50
#define min(a, b) ((a) < (b) ? (a) : (b))
#define POWER_SUPPLY_PROP_TEMP 1
union power_supply_propval { int intval; };
struct power_supply { int dummy; };
static struct power_supply the_psy;
static unsigned long jiffies = 1000;
static int have_psy, psy_err, psy_temp, lookups, reads;
#define time_before(a, b) ((long)((a) - (b)) < 0)
static unsigned long msecs_to_jiffies(unsigned ms) { return ms; }
static struct power_supply *power_supply_get_by_name(const char *n)
{ lookups++; return have_psy && n[0] == 'b' ? &the_psy : NULL; }
static int power_supply_get_property(struct power_supply *p, int prop, union power_supply_propval *v)
{ reads++; (void)p; (void)prop; v->intval = psy_temp; return psy_err; }
struct mtk_eink { struct power_supply *bat; int bat_temp; unsigned long bat_at; bool bat_read; };
%s
int main(void)
{
	struct mtk_eink e = { 0 };
	int bat, fail = 0;
#define T(pmic, want, wantbat) do { int r = eink_panel_temp(&e, pmic, &bat); \
	if (r != (want) || bat != (wantbat)) { printf("line %%d: got %%d bat %%d\n", __LINE__, r, bat); fail = 1; } } while (0)
#define NEW() (jiffies += 10000)
	T(27, 27, BAT_NONE);				/* no gauge yet: PMIC alone */
	if (lookups != 1 || reads != 0) fail = 1;
	T(27, 27, BAT_NONE);				/* cached for 10 s */
	if (lookups != 1) fail = 1;
	have_psy = 1; psy_temp = 267; NEW();
	T(27, 26, 267);					/* stock measurement 2026-12-08: 27 / 26.7 -> 26 */
	if (lookups != 2 || reads != 1) fail = 1;
	psy_temp = 100; jiffies += 9999;
	T(27, 26, 267);					/* not read again inside 10 s */
	if (reads != 1) fail = 1;
	jiffies += 1;
	T(27, 10, 100);
	if (reads != 2 || lookups != 2) fail = 1;
	psy_temp = 281; NEW(); T(27, 27, 281);		/* warmer battery: the PMIC value */
	psy_temp = 220; NEW(); T(0, 22, 220);		/* PMIC reads 0: battery alone */
	psy_temp = 9;   NEW(); T(5, 0, 9);		/* tenths truncated */
	psy_temp = 501; NEW(); T(27, 27, BAT_NONE);	/* outside 0..50 C: not used */
	psy_temp = -1;  NEW(); T(27, 27, BAT_NONE);
	psy_temp = -400; NEW(); T(27, 27, BAT_NONE);	/* open NTC */
	psy_temp = 500; NEW(); T(50, 50, 500);
	psy_temp = 250; psy_err = -11; NEW(); T(27, 27, BAT_NONE);	/* read error */
	psy_err = 0; NEW(); T(27, 25, 250);
	if (eink_panel_temp(&e, 30, NULL) != 25) fail = 1;
	puts(fail ? "FAIL" : "OK");
	return fail;
}
"""
    with tempfile.TemporaryDirectory() as t:
        c, exe = os.path.join(t, "bt.c"), os.path.join(t, "bt")
        open(c, "w").write(harness % src)
        r = subprocess.run([cc, "-Wall", "-Werror", "-o", exe, c], capture_output=True, text=True)
        assert r.returncode == 0, r.stderr
        r = subprocess.run([exe], capture_output=True, text=True)
        assert r.returncode == 0 and r.stdout.strip() == "OK", r.stdout


GEN_BOX_C = r"""
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "eink_core.h"
/* the driver's eink_job_driven and box rule (mtk_eink.c eink_gen_job), on random indices */
static unsigned rnd(void) { static unsigned s = 12345; s = s * 1103515245u + 12345u; return s >> 8; }
int main(void)
{
	static u16 idx[EINK_LW * EINK_LH];
	static u8 tab[EINK_TAB], ctrl[EINK_FW * EINK_FH];
	u8 *full = malloc(EINK_FRAME_SIZE), *box = malloc(EINK_FRAME_SIZE);
	/* the driver's row bookkeeping: one generated frame and a ring of three buffers, kept over all updates */
	u8 *gen = malloc(EINK_FRAME_SIZE), *ring[3] = { malloc(EINK_FRAME_SIZE), malloc(EINK_FRAME_SIZE), malloc(EINK_FRAME_SIZE) };
	static u8 ctrl0[EINK_FW * EINK_FH];
	struct eink_rows had = EINK_ROWS_NONE, rr[3] = { EINK_ROWS_NONE, EINK_ROWS_NONE, EINK_ROWS_NONE };
	int cut = 0, kept = 0, fills = 0;
	unsigned long copied = 0;

	for (int i = 0; i < (int)sizeof(ctrl0); i++)
		ctrl0[i] = (u8)rnd();
	eink_frame_init(gen, ctrl0);
	for (int t = 0; t < 120; t++) {
		struct eink_rect area = { 0, 0, EINK_LW - 1, EINK_LH - 1 }, a, drv = { EINK_LW, EINK_LH, -1, -1 }, ga;
		int n = 1 + rnd() % 3, px = 0;

		memset(tab, 0, sizeof(tab));
		for (int i = 0; i < 40; i++)
			tab[rnd() % EINK_TAB] = 1 + rnd() % 3;
		tab[0] = 0;
		memset(idx, 0, sizeof(idx));
		if (t % 4 == 3)		/* an area that is not full width */
			area = (struct eink_rect){ 8 * (rnd() % 20), rnd() % 100, 1000 + rnd() % 400, 600 + rnd() % 400 };
		for (int k = 0; k < n; k++) {	/* a few driven patches; every third test one at the left edge */
			int w = 1 + rnd() % 300, h = 1 + rnd() % 200;
			int x = t % 3 == 0 && !k ? rnd() % 30 : rnd() % (EINK_LW - w), y = rnd() % (EINK_LH - h);

			for (int yy = y; yy < y + h; yy++)
				for (int xx = x; xx < x + w; xx++)
					idx[yy * EINK_LW + xx] = rnd() % EINK_TAB;
		}
		a = eink_align(area);
		for (int y = a.t; y <= (a.b + 1 < EINK_LH - 1 ? a.b + 1 : EINK_LH - 1); y++)
			for (int x = a.l; x <= a.r; x++)
				if (tab[idx[y * EINK_LW + x] & (EINK_TAB - 1)] & 3) {
					px++;
					if (x < drv.l) drv.l = x;
					if (x > drv.r) drv.r = x;
					if (y < drv.t) drv.t = y;
					if (y > drv.b) drv.b = y;
				}
		if (!px)
			continue;
		ga = area;
		if (drv.t > ga.t) ga.t = drv.t;
		if (drv.b < ga.b) ga.b = drv.b;
		if (!(a.l == 0 && a.r == EINK_LW - 1) || drv.l >= EINK_READ_W - EINK_LW) {
			if (drv.l > ga.l) ga.l = drv.l;
			if (drv.r < ga.r) ga.r = drv.r;
			cut++;
		} else {
			kept++;
		}
		for (int i = 0; i < (int)sizeof(ctrl); i++)
			ctrl[i] = (u8)rnd();
		eink_frame_init(full, ctrl);
		eink_frame_init(box, ctrl);
		for (int i = 0; i < EINK_FRAME_SIZE; i += 3)	/* what an earlier update left in the data bytes */
			box[i + 1] = full[i + 1] = (u8)rnd();
		eink_frame_rows(full, tab, idx, &area, 0, EINK_LH);
		eink_frame_rows(box, tab, idx, &ga, 0, EINK_LH);
		if (memcmp(full, box, EINK_FRAME_SIZE)) {
			printf("test %d differs: area %d,%d-%d,%d box %d,%d-%d,%d\n", t, area.l, area.t, area.r, area.b,
			       ga.l, ga.t, ga.r, ga.b);
			return 1;
		}
		{	/* eink_gen_thread, eink_fill */
			struct eink_rows now = eink_area_rows(&ga), rows;
			int b = fills % 3;

			had = eink_rows_union(had, now);
			eink_frame_rows(gen, tab, idx, &ga, had.t, had.b + 1);
			had = now;
			rows = eink_rows_union(rr[b], now);
			if (fills < 3)
				memcpy(ring[b], gen, EINK_FRAME_SIZE);
			else
				memcpy(ring[b] + eink_rows_off(rows), gen + eink_rows_off(rows), eink_rows_len(rows));
			if (fills >= 3)
				copied += eink_rows_len(rows);
			rr[b] = now;
			fills++;
			eink_frame_init(full, ctrl0);
			eink_frame_rows(full, tab, idx, &area, 0, EINK_LH);
			if (memcmp(full, gen, EINK_FRAME_SIZE) || memcmp(full, ring[b], EINK_FRAME_SIZE)) {
				printf("test %d: rows kept wrong\n", t);
				return 1;
			}
		}
	}
	if (copied >= (unsigned long)(fills - 3) * EINK_FRAME_SIZE) {
		printf("nothing saved\n");
		return 1;
	}
	printf("same %d %d\n", cut, kept);
	return 0;
}
"""


def check_gen_box():
    """Frames generated for the box of the driven pixels equal those of the whole area (eink_gen_job)."""
    import subprocess
    import tempfile
    code = open(os.path.join(DRV, "mtk_eink.c")).read()
    gen = body(code, "eink_gen_job")
    assert gen.index("j->driven = eink_job_driven(j);") < gen.index("eink_generate(e, j->set, j->tabs, j->idx, j->n, ga)")
    assert "ga.t = max(ga.t, j->drv.t);" in gen and "ga.b = min(ga.b, j->drv.b);" in gen
    assert "if (!(a.l == 0 && a.r == EINK_LW - 1) || j->drv.l >= EINK_READ_W - EINK_LW) {" in gen
    assert gen.count("eink_job_driven(") == 1 and "j->area)" not in gen.replace("eink_align(j->area)", "")
    src = os.path.join(ROOT, "mainline", "eink")
    with tempfile.TemporaryDirectory() as d:
        c = os.path.join(d, "genbox.c")
        open(c, "w").write(GEN_BOX_C)
        exe = os.path.join(d, "genbox")
        subprocess.run(["cc", "-O2", "-Wall", "-Werror", "-I", src, "-o", exe, c, os.path.join(src, "eink_core.c")], check=True)
        r = subprocess.run([exe], capture_output=True, text=True)
        assert r.returncode == 0 and r.stdout.startswith("same "), r.stdout + r.stderr
        cut, kept = map(int, r.stdout.split()[1:])
        assert cut >= 10 and kept >= 5, (cut, kept)      # both rules were exercised


def main():
    check_gen_box()
    check_patch()
    check_engine()
    check_pmic_panel()
    check_config()
    print("ok")


if __name__ == "__main__":
    main()
