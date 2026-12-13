#!/usr/bin/env python3
"""Self-test for mainline/patches/0029-usb-musb-mediatek-restore-glue-after-system-sleep.patch: after the SPM deep
sleep the MediaTek musb glue must restore what only mtk_musb_init() sets (L1 interrupt mask, DMA interrupt mask,
toggle enables, PHY), and soft-disconnect before the sleep. With the kernel source in work/src/mainline/linux-*,
checks that the patch is applied there or applies cleanly."""
import glob
import os
import subprocess

REPO = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")
P = os.path.join(REPO, "mainline", "patches", "0029-usb-musb-mediatek-restore-glue-after-system-sleep.patch")


def added(patch):
    return "\n".join(l[1:] for l in patch.splitlines() if l.startswith("+") and not l.startswith("+++"))


def check(code):
    sus = code[code.index("static int mtk_musb_suspend("):code.index("static int mtk_musb_resume(")]
    assert "musb_writeb(musb->mregs, MUSB_POWER, power & ~MUSB_POWER_SOFTCONN);" in sus
    res = code[code.index("static int mtk_musb_resume("):code.index("static DEFINE_SIMPLE_DEV_PM_OPS")]
    # every register mtk_musb_init() writes once is written again, the L1 mask last (interrupts back on)
    for w in ("musb_writew(musb->mregs, MUSB_TXTOGEN, MTK_TOGGLE_EN);", "musb_writew(musb->mregs, MUSB_RXTOGEN, MTK_TOGGLE_EN);",
              "musb_writel(musb->mregs, MUSB_HSDMA_INTR,", "musb_writel(musb->mregs, USB_L1INTM,"):
        assert w in res, w
    assert res.index("phy_exit(glue->phy);") < res.index("phy_init(glue->phy);") < res.index("musb_writel(musb->mregs, USB_L1INTM")
    # PHY power count kept balanced: off/on only outside role none (0028: the PHY is off in none)
    assert res.count("if (glue->role != USB_ROLE_NONE)") == 2
    assert "if (!musb)\n\t\treturn 0;" in sus and "if (!musb)\n\t\treturn 0;" in res
    assert ".pm = pm_sleep_ptr(&mtk_musb_pm_ops)," in code


def main():
    patch = open(P).read()
    check(added(patch))
    srcs = sorted(glob.glob(os.path.join(REPO, "work", "src", "mainline", "linux-*")))
    srcs = [s for s in srcs if os.path.isdir(s)]
    state = "no kernel source"
    if srcs:
        f = os.path.join(srcs[-1], "drivers", "usb", "musb", "mediatek.c")
        s = open(f).read()
        if "static int mtk_musb_resume(" in s:
            check(s)
            state = "applied"
        else:
            r = subprocess.run(["patch", "-p1", "--dry-run", "-s"], cwd=srcs[-1], stdin=open(P), capture_output=True)
            assert r.returncode == 0, r.stdout + r.stderr
            state = "applies"
    print("musb resume patch self-test OK (%s)" % state)


if __name__ == "__main__":
    main()
