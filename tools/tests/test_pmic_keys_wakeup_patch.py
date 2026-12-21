#!/usr/bin/env python3
"""Self-test for mainline/patches/0032-input-mtk-pmic-keys-wakeup-event.patch: a wakeup key (the power key) is a
wakeup event on every edge, so a press while a suspend is on its way aborts it and no suspend starts before user
space saw the press (2026-12-21: such a press let the reader sleep anyway; its mark later cancelled the mark of
the real wake press). Static checks on the patch text and, with the kernel source in work/src/mainline/linux-*,
on the patched file; b6-suspend's side (wait for the cancel after an aborted suspend) is in test_b6suspend.py."""
import glob
import os
import re

REPO = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")
P32 = os.path.join(REPO, "mainline", "patches", "0032-input-mtk-pmic-keys-wakeup-event.patch")
P04 = os.path.join(REPO, "mainline", "patches", "0004-input-mtk-pmic-keys-mt6357-release-irq.patch")


def added(patch):
    return "\n".join(l[1:] for l in patch.splitlines() if l.startswith("+") and not l.startswith("+++"))


def check(code):
    h = code[code.index("static irqreturn_t mtk_pmic_keys_irq_handler_thread("):code.index("static int mtk_pmic_key_setup(")]
    # only wakeup keys; the state read from the PMIC decides, as for the input event
    blk = h[h.index("if (info->wakeup) {"):h.index("input_report_key(")]
    assert h.index("pressed = !key_deb;") < h.index("if (info->wakeup) {") < h.index("input_report_key(")
    # held: active, but bounded (a lost release must not keep the reader awake for good)
    assert re.search(r"if \(pressed\) \{\s*pm_wakeup_event\(info->keys->dev, MTK_PMIC_KEY_HELD_MS\);", blk), blk
    assert "pm_stay_awake" not in code
    # released: the long timer is dropped (pm_wakeup_event never shortens one), then a short one for user space
    assert re.search(r"else \{\s*pm_relax\(info->keys->dev\);\s*pm_wakeup_event\(info->keys->dev, MTK_PMIC_KEY_RELEASED_MS\);", blk), blk
    held = int(re.search(r"#define MTK_PMIC_KEY_HELD_MS\s+(\d+)", code).group(1))
    rel = int(re.search(r"#define MTK_PMIC_KEY_RELEASED_MS\s+(\d+)", code).group(1))
    assert 1000 < held <= 10000 and 100 <= rel <= 1000, (held, rel)     # longer than a short press; b6keys + script
    # pm_wakeup_event needs the device's wakeup source: created in probe for a "wakeup-source" key, once
    pr = code[code.index("static int mtk_pmic_keys_probe("):]
    assert re.search(r'of_property_read_bool\(child, "wakeup-source"\)\) \{\s*keys->keys\[index\]\.wakeup = true;\s*'
                     r"if \(!device_can_wakeup\(keys->dev\)\) \{\s*error = devm_device_init_wakeup\(keys->dev\);", pr), pr[:400]
    assert pr.index("devm_device_init_wakeup") < pr.index("mtk_pmic_key_setup(keys, &keys->keys[index])")
    assert "#include <linux/pm_wakeup.h>" in code
    # the wake itself stays as it was
    assert code.count("enable_irq_wake(") == 2 and code.count("disable_irq_wake(") == 2


def main():
    patch = open(P32).read()
    a = added(patch)
    assert "pm_wakeup_event(info->keys->dev, MTK_PMIC_KEY_HELD_MS)" in a and "pm_relax(info->keys->dev)" in a
    assert "devm_device_init_wakeup(keys->dev)" in a
    assert patch.count("\n--- a/") == 1 and "drivers/input/keyboard/mtk-pmic-keys.c" in patch
    # no hunk of this patch starts inside the lines patch 0004 touches (same file)
    assert "key_release_irq" not in patch and "mtk-pmic-keys.c" in open(P04).read()
    trees = sorted(glob.glob(os.path.join(REPO, "work", "src", "mainline", "linux-*")))
    f = trees and os.path.join(trees[-1], "drivers", "input", "keyboard", "mtk-pmic-keys.c")
    if f and os.path.exists(f) and "MTK_PMIC_KEY_HELD_MS" in open(f).read():
        check(open(f).read())
        print("pmic keys wakeup patch self-test OK (patch + patched source)")
    else:
        print("pmic keys wakeup patch self-test OK (patch only; no patched kernel tree)")


if __name__ == "__main__":
    main()
