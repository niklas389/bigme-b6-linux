#!/usr/bin/env python3
"""Static self-test for mainline/init-test.c (the test init runs only on the device; the build compiles it):
watchdog pinger (R10, docs/m4-display-safety.md): started first in main(), opens /dev/watchdog, pings with
WDIOC_KEEPALIVE every 10 s (< half the 31 s timeout), never writes the magic close 'V' (which would stop the
watchdog) and never disables it (WDIOC_SETOPTIONS); kernel side: patch 0014 (start at probe), DT node, nowayout and
pretimeout panic governor in b6.config; frames bind for M4-2."""
import os
import re
import subprocess
import sys
import tempfile

SRC = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "mainline", "init-test.c")


def vcom_cases(code):
    """vcom_text() compiled on the host, on made-up partitions."""
    fn = re.search(r"static int vcom_text\(.*?\n\}\n", code, re.S).group(0)
    prog = """#include <stdio.h>
#include <string.h>
%s
int main(void)
{
	static unsigned char b[0x400];
	char t[16];
	size_t n = fread(b, 1, sizeof(b), stdin);
	int k = vcom_text(b, n, t, sizeof(t));

	printf("%%d %%s", k, k ? t : "");
	return 0;
}
""" % fn
    magic = bytes.fromhex("88168858")

    def part(text, size=None, m=magic, total=0x400):
        size = len(text) if size is None else size
        return (m + size.to_bytes(4, "little") + b"vcom").ljust(0x200, b"\0").ljust(0x200) + text.ljust(total - 0x200, b"\0")
    cases = [(part(b"-1230\n"), "5 -1230"), (part(b"-990\n"), "4 -990"), (part(b"-1230"), "5 -1230"),
             (part(b"-1230\r\n"), "5 -1230"), (part(b"1230\n"), "0 "), (part(b"-12a0\n"), "0 "), (part(b"--123\n"), "0 "),
             (part(b"-12\n"), "0 "), (part(b""), "0 "), (part(b"-1230\n", 0xffffffff), "0 "),
             (part(b"-1230\n", m=b"\0" * 4), "0 "), (b"\0" * 0x400, "0 "), (b"\xff" * 0x400, "0 "),
             (part(b"-1230\n")[:0x200], "0 "), (part(b"-1230\n", 3), "0 ")]
    with tempfile.TemporaryDirectory() as d:
        exe = os.path.join(d, "v")
        subprocess.run(["cc", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined", "-x", "c", "-", "-o", exe],
                       input=prog, text=True, check=True)
        return [(i, got, want) for i, (data, want) in enumerate(cases)
                if (got := subprocess.run([exe], input=data, capture_output=True, check=True).stdout.decode()) != want]


def main():
    s = open(SRC).read()
    code = re.sub(r"/\*.*?\*/|//[^\n]*", "", s, flags=re.S)
    fails = 0

    def check(name, cond):
        nonlocal fails
        print(("ok   " if cond else "FAIL ") + name)
        fails += not cond

    m = re.search(r"static void wdt_pinger\(void\)\n\{(.*?)\n\}\n", code, re.S)
    body = m.group(1) if m else ""
    check("pinger exists", bool(m))
    check("opens /dev/watchdog", '"/dev/watchdog"' in body)
    check("pings with WDIOC_KEEPALIVE every 10 s", "WDIOC_KEEPALIVE" in body and re.search(r"sleep\(10\)", body))
    check("never magic close / never disables", not re.search(r"""['"]V['"]|WDIOC_SETOPTIONS|WDIOS_DISABLECARD""",
                                                               code))
    check("named b6wdping (test stops it with kill -STOP)", '"b6wdping"' in body)
    mn = code[code.find("int main(void)"):]
    check("started before the first report", 0 <= mn.find("wdt_pinger();") < mn.find('report("at init")'))
    check("frames bound into the chroot", '"/alpine/run/b6frames"' in code)
    # E3b: handover to the mainline root on p42 only with its marker, after the gadget (2 ACM) is bound and the
    # watchdog pinger runs (it keeps running in the new root); /dev, /proc, /sys moved, then /sbin/init
    def fn(sig):
        m = re.search(r"static %s\n\{(.*?)\n\}\n" % re.escape(sig), code, re.S)
        return m.group(1) if m else ""
    mrb, mnr, rsr, isr = fn("void mainroot(void)"), fn("int main_root(void)"), fn("int rescue_root(void)"), \
        fn("int is_root(const char *dir)")
    check("is_root: marker /etc/b6-mainline and executable /sbin/init",
          '"%s/etc/b6-mainline"' in isr and '"%s/sbin/init"' in isr and "X_OK" in isr)
    check("main root on partition linux, rescue on super; main first",
          'find_part("linux"' in mnr and 'find_part("super"' in rsr and "!main_root() && !rescue_root()" in mrb)
    check("main root: marker checked before the counter is written",
          mnr.index('is_root("/newroot")') < mnr.index("b6boot.count") and 'is_root("/newroot")' in rsr)
    check("main root: rescue once-file consumed (unlink + sync) before use",
          mnr.index('unlink("/newroot/b6root.once")') < mnr.index("sync();") < mnr.index("rescue requested"))
    check("main root: counter >= BOOT_TRIES -> rescue; else written n+1 and fsynced",
          "#define BOOT_TRIES 2" in code and "n >= BOOT_TRIES" in mnr
          and mnr.index("n >= BOOT_TRIES") < mnr.index("O_WRONLY | O_CREAT | O_TRUNC") < mnr.index("fsync(fd)"))
    check("mainroot: moves /dev /proc /sys, then chroot + exec /sbin/init",
          '"/dev", "/proc", "/sys"' in mrb and mrb.index("MS_MOVE") < mrb.index("chroot(\".\")")
          < mrb.index('execl("/sbin/init"'))
    wr = fn("void wait_ready(void)")
    check("no fixed 10 s wait: polls UDC + root partition (linux or super), at most 100 x 100 ms",
          'wait_ready();' in mn and "sleep(10);\n\t{" not in mn and '"/sys/class/udc"' in wr
          and 'find_part("linux"' in wr and 'find_part("super"' in wr and "i < 100" in wr and "usleep(100000)" in wr
          and mn.find('report("at init")') < mn.find("wait_ready();") < mn.find("gadget(udc"))
    check("mainroot after the pinger and the gadget bind",
          mn.find("wdt_pinger();") < mn.find("gadget(udc") < mn.find("mainroot();"))
    bad = vcom_cases(code)
    check("vcom partition: valid texts read, everything else refused %s" % (bad or ""), not bad)
    pv = fn("void panel_vcom(void)")
    check("vcom handed to the PMIC driver before a root is started; found by name, value never logged",
          mn.find("wait_ready();") < mn.find("panel_vcom();") < mn.find("mainroot();")
          and 'find_part("vcom"' in pv and '"/%s/vcom"' in pv and not re.search(r"say\([^;]*txt", pv))
    pdb = fn("int pick_debian(void)")
    check("pick_debian (legacy p42): once-file renamed and synced before use, b6root otherwise",
          'rename("/newroot/b6root.once", "/newroot/b6root.used")' in pdb and pdb.index("rename(") < pdb.index("sync();")
          < pdb.index('read_word("/newroot/b6root"'))
    check("pick_debian: only \"debian\", with /debian/etc/b6-mainline and /debian/sbin/init",
          'strcmp(sel, "debian")' in pdb and '"/newroot/debian/etc/b6-mainline"' in pdb
          and '"/newroot/debian/sbin/init"' in pdb)
    check("rescue: legacy Debian bound over /newroot after the marker check",
          rsr.index('is_root("/newroot")') < rsr.index("pick_debian()")
          and 'mount("/newroot/debian", "/newroot", NULL, MS_BIND, NULL)' in rsr)
    check("gadget: two ACM ports (shell, b6net)", '"/functions/acm.GS1"' in code and "acm.GS0" in code)
    root = os.path.join(os.path.dirname(SRC), "..")
    patch = open(os.path.join(root, "mainline", "patches", "0014-watchdog-mtk_wdt-start-at-boot.patch")).read()
    check("patch 0014 starts the watchdog in probe and marks it running",
          '"mediatek,start-at-boot"' in patch and "+\t\tif (!mtk_wdt_start(wdt_dev)) {" in patch
          and "+\t\t\tset_bit(WDOG_HW_RUNNING, &wdt_dev->status);" in patch)
    dtsi = open(os.path.join(root, "mainline", "dts", "mt6765.dtsi")).read()
    node = dtsi[dtsi.find("watchdog: toprgu@10007000 {"):]
    node = node[:node.find("};")]
    check("DT watchdog: start-at-boot and stock SPI 139", "mediatek,start-at-boot;" in node
          and "GIC_SPI 139 " in node)
    rm = dtsi[dtsi.find("watchdog: toprgu@10007000 {"):]
    rm = rm[:rm.find("\n\t};")]
    check("DT watchdog: stock reboot-mode (NONRST_REG2 +0x24, bootloader = 3) as syscon child",
          '"syscon", "simple-mfd"' in rm and 'compatible = "syscon-reboot-mode";' in rm and "offset = <0x24>;" in rm
          and "mask = <0xf>;" in rm and "mode-bootloader = <0x3>;" in rm and "mode-recovery = <0x2>;" in rm)
    cfg = open(os.path.join(root, "mainline", "b6.config")).read()
    check("nowayout, pretimeout panic governor, handle boot",
          all(re.search("^%s$" % re.escape(x), cfg, re.M) for x in (
              "CONFIG_WATCHDOG_NOWAYOUT=y", "CONFIG_WATCHDOG_PRETIMEOUT_GOV_PANIC=y",
              "CONFIG_WATCHDOG_PRETIMEOUT_DEFAULT_GOV_PANIC=y"))
          and not re.search(r"^CONFIG_WATCHDOG_OPEN_TIMEOUT=[1-9]", cfg, re.M))
    print("FAILED" if fails else "all passed")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
