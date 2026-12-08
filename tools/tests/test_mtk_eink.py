#!/usr/bin/env python3
"""Self-test for step E0 (docs/m4-display-safety.md "E0 review and plan"): static checks of the scanout hook
(mainline/patches/0015-*), the engine spike (mainline/drivers/mtk_eink.c) and the E0 config, plus the host-built
b6e0 (initramfs/b6e0.c) refusal and verdict logic against fake debugfs/manifest files (B6E0_NOKMS)."""
import os
import re
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", ".."))
PATCH = os.path.join(ROOT, "mainline", "patches", "0015-drm-mediatek-eink-scanout-hook.patch")
ENGINE = os.path.join(ROOT, "mainline", "drivers", "mtk_eink.c")
CONFIG = os.path.join(ROOT, "mainline", "b6.config")
B6E0 = os.path.join(ROOT, "initramfs", "b6e0.c")
FRAME = 432 * 1089 * 3


def body(src, name):
    """Text of the C function `name` (from its definition line to the closing brace in column 0)."""
    m = re.search(r"^[a-z].*\b%s\(.*\)\n\{\n" % re.escape(name), src, re.M)
    assert m, name
    end = src.index("\n}\n", m.end())
    return src[m.end():end]


def check_static():
    patch = open(PATCH).read()
    added = "\n".join(l[1:] for l in patch.splitlines() if l.startswith("+") and not l.startswith("+++"))
    # hook API: refuses CRTCs that do not write registers in the vblank IRQ; callback under config_lock
    assert "shadow_register" in added and "cmdq_client.chan" in added and "-EOPNOTSUPP" in added
    hook_irq = body(added, "mtk_crtc_hook_irq")
    assert "spin_lock(&mtk_crtc->config_lock)" in hook_irq and "spin_unlock(&mtk_crtc->config_lock)" in hook_irq
    assert "mtk_ddp_comp_layer_config" in hook_irq and "planes[0]" in hook_irq
    take = body(added, "mtk_crtc_take_hook")
    assert "pending.config = true" in take and "pending_planes = true" in take   # user plane restored
    assert "WRITE_ONCE(mtk_crtc->hook, NULL)" in take
    # user plane configs not written while the hook owns layer 0; disable removes the hook first
    assert re.search(r"if \(READ_ONCE\(mtk_crtc->hook\)\)\n\t\treturn;", added)
    assert "hook->disabled(hctx)" in added
    assert "dev_warn(drm->dev, \"e-ink engine" in added and "mtk_eink_fini(drm);" in added
    assert "mediatek-drm-$(CONFIG_DRM_MEDIATEK_EINK) += mtk_eink.o eink_core.o" in added

    src = open(ENGINE).read()
    code = re.sub(r"/\*.*?\*/", "", src, flags=re.S)
    # no panel power path, no direct hardware access
    for bad in ("b6epd", "b6_epd", "B6EPD", "tps65185", "i2c", "gpio", "regulator", "writel", "readl", "ioremap"):
        assert bad not in code.lower() if bad.islower() else bad not in code, bad
    vb = body(code, "eink_vblank")
    for bad in ("memcpy", "memset", "vmalloc", "kmalloc", "fnv", "eink_frame", "mutex", "msleep", "wait_event"):
        assert bad not in vb, "IRQ path uses " + bad
    assert "e->state = RUN_ABORT" in vb and "e->dma[RING]" in vb             # rt underrun -> idle frame
    fill = body(code, "eink_fill")
    assert "memcpy(e->buf[" in fill and "e->buf[f % RING]," in fill and "fnv" not in fill  # write-only copy
    stream = body(code, "eink_stream")
    assert stream.count("eink_fnv64(e->buf[") == 1 and "} else {" in stream    # read-back only in verify mode
    assert stream.index("eink_fnv64(e->buf[") > stream.index("} else {")
    assert "mtk_crtc_clear_scanout_hook" in stream and "crtc_off" in stream
    # vblank IRQ held on for the whole run (trial 1: DRM's 5 s off-delay stalled the runs)
    assert stream.index("drm_crtc_vblank_get") < stream.index("mtk_crtc_set_scanout_hook")
    assert stream.count("drm_crtc_vblank_put") == 2 and stream.rindex("drm_crtc_vblank_put") > \
        stream.index("mtk_crtc_clear_scanout_hook")
    free = body(code, "eink_free_run")
    assert "dma_free_wc" in free
    run = body(code, "eink_run")
    assert run.index("eink_free_run") > run.index("wait_for_completion")     # buffers freed after the hook is gone
    assert "upper_32_bits" in code and "ti < 0 || ti > 13" in run

    cfg = open(CONFIG).read().splitlines()
    assert "# CONFIG_B6_EPD_PMIC_POWER is not set" in cfg and "CONFIG_B6_EPD_PMIC_POWER=y" not in cfg
    assert "CONFIG_DRM_MEDIATEK_EINK=y" in cfg


def check_b6e0(d):
    exe = os.path.join(d, "b6e0")
    subprocess.run(["cc", "-Wall", "-Wextra", "-Werror", "-O2", "-o", exe, B6E0], check=True)
    man = os.path.join(d, "manifest.txt")
    open(man, "w").write("0 3 6\ninit_r13 fixed 13 51 00000000000000aa\ngc16_up_r9 temp 9 29 1234abcd5678ef00\n")
    tmpl = os.path.join(d, "template.raw")
    open(tmpl, "wb").write(bytes(FRAME))
    dbg = os.path.join(d, "dbg")
    os.mkdir(dbg)
    env = dict(os.environ, B6E0_NOKMS="1", B6E0_PMIC=os.path.join(d, "nopmic"), B6E0_DEBUGFS=dbg,
               B6E0_MANIFEST=man, B6E0_TEMPLATE=tmpl, B6E0_PINS=os.path.join(d, "nopins"))

    def go(*args, result=None, **over):
        if result is not None:
            open(os.path.join(dbg, "result"), "w").write(result)
            open(os.path.join(dbg, "run"), "w").close()
        e = dict(env, **over)
        r = subprocess.run([exe, *args], capture_output=True, text=True, env=e)
        return r.returncode, r.stdout + r.stderr

    def res(name="gc16_up_r9", mode="rt", frames=29, fnv="1234abcd5678ef00", iv=(12120, 12140), rb=0, mm=0,
            status="ok"):
        return ("name %s mode %s\nframes %d fnv %s\ngen_us_max 9000 copy_us_max 900\nlatched %d underruns 0 "
                "state done\ninterval_us %d %d\nreadback %d mismatch %d\nerror 0\nstatus %s\n"
                % (name, mode, frames, fnv, frames + 1, iv[0], iv[1], rb, mm, status))

    # refusals
    assert go()[0] == 2 and go("rt")[0] == 2 and go("fast", "init_r13")[0] == 2
    assert go("rt", "gc16_up_r7")[0] == 2                                     # not in the manifest
    pm = os.path.join(d, "pmic")
    open(pm, "w").close()
    code, out = go("rt", "gc16_up_r9", B6E0_PMIC=pm)
    assert code == 2 and "power interface" in out, out                        # power interface present
    bad = os.path.join(d, "bad.raw")
    t = bytearray(FRAME)
    t[4] = 0x40                                                              # drive data in the template
    open(bad, "wb").write(t)
    assert go("rt", "gc16_up_r9", B6E0_TEMPLATE=bad)[0] == 2
    # verdicts
    code, out = go("rt", "gc16_up_r9", result=res())
    assert code == 0 and "rt gc16_up_r9: PASS" in out, out
    # the run file got the command
    assert open(os.path.join(dbg, "run")).read() == "rt gc16_up_r9"
    assert go("rt", "gc16_up_r9", result=res(fnv="1234abcd5678ef01"))[0] == 3  # FNV differs
    assert go("rt", "gc16_up_r9", result=res(frames=28))[0] == 3              # frame count differs
    assert go("rt", "gc16_up_r9", result=res(iv=(9000, 12140)))[0] == 3       # interval too short
    assert go("rt", "gc16_up_r9", result=res(iv=(12120, 24300)))[0] == 3      # missed vblank
    assert go("rt", "gc16_up_r9", result=res(status="fail"))[0] == 3          # kernel says fail
    assert go("verify", "gc16_up_r9", result=res(mode="verify", rb=29))[0] == 0
    assert go("verify", "gc16_up_r9", result=res(mode="verify", rb=29, mm=1))[0] == 3
    assert go("verify", "gc16_up_r9", result=res(mode="verify", rb=28))[0] == 3
    code, out = go("rt", "init_r13", result=res())                            # result of another run
    assert code == 3, out


def main():
    check_static()
    with tempfile.TemporaryDirectory() as d:
        check_b6e0(d)
    print("ok")


if __name__ == "__main__":
    main()
