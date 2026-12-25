#!/usr/bin/env python3
"""Self-test for tools/boot_template.py (boot image template from constants: CI builds have no stock dump),
its use in tools/avb_footer.sh and mainline/build.sh, and for b6-panel-data (the reader copies its own waveform
partition to the root file system; the boot image carries no panel data).
With the stock dump present (dumps/2026-12-06/full/boot_a.bin): the generated header equals the stock header
outside the size and id fields, a repack from both templates is byte-identical, and the AVB values match."""
import os
import re
import subprocess
import sys
import tempfile

REPO = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
TOOL = os.path.join(REPO, "tools", "boot_template.py")
STOCK = os.path.join(REPO, "dumps", "2026-12-06", "full", "boot_a.bin")
PANEL = os.path.join(REPO, "rootfs", "overlay", "usr", "local", "sbin", "b6-panel-data")


def rd(*p):
    return open(os.path.join(REPO, *p)).read()


def run(*a, **k):
    return subprocess.run(a, capture_output=True, text=True, **k)


def template(t):
    img = os.path.join(t, "tpl.img")
    r = run(sys.executable, TOOL, "image", img)
    assert r.returncode == 0, r
    h = open(img, "rb").read()
    assert len(h) == 0x800 and h[:8] == b"ANDROID!"
    avb = run(sys.executable, TOOL, "avb").stdout.split("\n")
    assert avb[0] == "size 33554432" and sum(1 for l in avb if l.startswith("prop com.android.build.boot.")) == 3
    assert run(sys.executable, TOOL).returncode != 0
    # repack from the template: sizes and id filled in, the parts where the header says
    parts = {}
    for n, size in (("kernel", 5000), ("ramdisk", 3000), ("dtb", 700)):
        parts[n] = os.path.join(t, n)
        open(parts[n], "wb").write(os.urandom(size))
    out = os.path.join(t, "out.img")
    args = ["-o", out, "--kernel", parts["kernel"], "--ramdisk", parts["ramdisk"], "--dtb", parts["dtb"],
            "--cmdline", "bootopt=64S3,32N2,64N2 test"]
    r = run(sys.executable, os.path.join(REPO, "tools", "repack_boot.py"), img, *args)
    assert r.returncode == 0, r
    o = open(out, "rb").read()
    assert o[0x800:0x800 + 5000] == open(parts["kernel"], "rb").read()
    if os.path.exists(STOCK):
        s = bytearray(open(STOCK, "rb").read(0x800))
        g = bytearray(h)
        for off, n in ((8, 4), (16, 4), (576, 32), (1648, 4)):       # kernel/ramdisk/dtb sizes, id
            s[off:off + n] = bytes(n)
            g[off:off + n] = bytes(n)
        assert s == g, "generated header differs from the stock header"
        out2 = os.path.join(t, "out2.img")
        args[1] = out2
        assert run(sys.executable, os.path.join(REPO, "tools", "repack_boot.py"), STOCK, *args).returncode == 0
        assert open(out2, "rb").read() == o, "repack from the stock template differs"
        info = run("avbtool", "info_image", "--image", STOCK)
        if info.returncode == 0:
            assert "Image size:               33554432 bytes" in info.stdout
            for l in avb:
                if l.startswith("prop "):
                    k, v = l[5:].split(":", 1)
                    assert "Prop: %s -> '%s'" % (k, v) in info.stdout, l
        return "with the stock dump"
    return "no stock dump"


def static():
    b = rd("mainline", "build.sh")
    # no panel data in the image; the stock dump is not needed; test frames from the waveform only on request
    assert "lib/firmware/b6" not in b.replace("/lib/firmware/b6/, device-local", "") and "b6_dither2.py" not in b
    assert 'python3 "$REPO/tools/boot_template.py" image "$TEMPLATE"' in b and "dumps/2026-12-06" not in b
    gate = b.index('if [ "${B6_PANEL_TESTS:-}" = 1 ]; then')
    assert all(b.index(x) > gate for x in ("WAVEFORM=${WAVEFORM", "du-seq", "playraw init_r13"))
    assert b.index("\nfi\n", gate) < b.index('-o "$R/init"')
    f = rd("tools", "avb_footer.sh")
    assert 'python3 "$REPO/tools/boot_template.py" avb' in f and f.count("add_hash_footer") == 1
    unit = rd("debian", "overlay", "etc", "systemd", "system", "b6-panel-data.service")
    assert "Before=einkd.service" in unit and "ExecStart=/usr/local/sbin/b6-panel-data" in unit
    assert "b6-panel-data.service" in rd("debian", "overlay", "etc", "systemd", "system", "einkd.service")
    db = rd("debian", "build.sh")
    pk = open(os.path.join(REPO, "debian", "pkg.sh")).read()      # the stage is built as packages
    assert re.search(r"for f in [^;]*\bb6-panel-data\b[^;]*;", pk) and 'UNITS_base="b6-panel-data.service' in pk
    assert "/usr/lib/firmware/b6/*.bin" in rd("debian", "install.sh")


def panel(t):
    part, fw = os.path.join(t, "part"), os.path.join(t, "fw")
    data = os.urandom(70000)
    open(part, "wb").write(data)
    env = dict(os.environ, B6_FW_DIR=fw, B6_WAVEFORM_PART=part, B6_PART_WAIT="2")
    r = run("sh", PANEL, env=env)
    assert r.returncode == 0 and "copied" in r.stdout, r
    wf = os.path.join(fw, "waveform.bin")
    assert open(wf, "rb").read() == data and os.stat(wf).st_mode & 0o777 == 0o644
    m = os.stat(wf).st_mtime_ns
    r = run("sh", PANEL, env=env)                      # present with the right size: untouched
    assert r.returncode == 0 and r.stdout == "" and os.stat(wf).st_mtime_ns == m, r
    open(wf, "wb").write(b"short")                      # damaged: copied again
    assert run("sh", PANEL, env=env).returncode == 0 and open(wf, "rb").read() == data
    r = run("sh", PANEL, env=dict(env, B6_WAVEFORM_PART=os.path.join(t, "none")))
    assert r.returncode == 1 and "no waveform partition" in r.stderr, r
    assert not os.path.exists(wf + ".new")
    src = open(PANEL).read()
    assert "curl" not in src and "wget" not in src


def main():
    static()
    with tempfile.TemporaryDirectory() as t:
        how = template(t)
        panel(t)
    print("boot template self-test OK (%s)" % how)


if __name__ == "__main__":
    main()
