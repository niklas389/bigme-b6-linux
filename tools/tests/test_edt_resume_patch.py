#!/usr/bin/env python3
"""Self-test for mainline/patches/0031-input-edt-ft5x06-resume-work.patch (the touch controller's 300 ms reset
settle time no longer blocks the system resume: 314 ms of every wake-up, trace 2026-12-18) and for the read-back
logging of patch 0011 (ICN6211 init table: only registers that differ are logged; a line per register cost 40 ms
of every display enable). Static checks on the patch text and, with the kernel source in work/src/mainline/linux-*,
on the patched files."""
import glob
import os
import re

REPO = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")
P31 = os.path.join(REPO, "mainline", "patches", "0031-input-edt-ft5x06-resume-work.patch")
P11 = os.path.join(REPO, "mainline", "patches", "0011-drm-bridge-icn6211-init-table.patch")


def added(patch):
    return "\n".join(l[1:] for l in patch.splitlines() if l.startswith("+") and not l.startswith("+++"))


def check_edt(code):
    res = code[code.index("static int edt_ft5x06_ts_resume("):code.index("static DEFINE_SIMPLE_DEV_PM_OPS")]
    sus = code[code.index("static int edt_ft5x06_ts_suspend("):code.index("static int edt_ft5x06_ts_resume(")]
    wrk = code[code.index("static void edt_ft5x06_ts_resume_work(struct work_struct *work)\n{"):
               code.index("static int edt_ft5x06_ts_suspend(")]
    # resume: power and reset as before, then the late part 300 ms later; no sleep of that length, no irq enable
    assert "msleep(300)" not in res and "enable_irq" not in res and "restore_reg_parameters" not in res
    assert res.index("regulator_enable(tsdata->vcc)") < res.index("gpiod_set_value_cansleep(reset_gpio, 0);") < \
        res.index("schedule_delayed_work(&tsdata->resume_work, msecs_to_jiffies(300));")
    # the work: restore, then the irq (disabled by the suspend), factory mode again
    assert wrk.index("edt_ft5x06_restore_reg_parameters(tsdata);") < wrk.index("enable_irq(tsdata->client->irq);")
    assert "edt_ft5x06_factory_mode(tsdata)" in wrk
    # a suspend inside the settle time: work cancelled, the chip is not written, the irq is not disabled twice
    assert sus.index("late = cancel_delayed_work_sync(&tsdata->resume_work);") < sus.index("PMOD_REGISTER_HIBERNATE")
    assert "ret = late ? 0 : regmap_write(" in sus
    assert "if (!late)\n\t\tdisable_irq(tsdata->client->irq);" in sus and sus.count("disable_irq(") == 1
    # set up in probe before anything can fail into remove; remove cancels and balances the irq depth
    assert code.index("INIT_DELAYED_WORK(&tsdata->resume_work, edt_ft5x06_ts_resume_work);") > \
        code.index("static int edt_ft5x06_ts_probe(")
    rem = code[code.index("static void edt_ft5x06_ts_remove("):code.index("static void edt_ft5x06_ts_resume_work(struct work_struct *work)\n{")]
    assert "if (cancel_delayed_work_sync(&tsdata->resume_work))\n\t\tenable_irq(tsdata->client->irq);" in rem


def check_icn(code):
    f = code[code.index("static int chipone_init_table_once("):code.index("static void chipone_atomic_enable(")]
    # the board's timing is the default; a shorter wait (parameter, never longer than the board's) is only kept
    # when every write worked and every register read back equal, else the init runs again as the board does it
    # (2026-12-21 trial, #205: 90, 40, 20, 10, 5, 0 ms, 11-13 warm enables each, all read back equal.)
    # Short when the supply was on before the enable (after a system sleep: since the touch panel's resume) and an
    # init has passed since the probe; else the board's timing.
    assert "#define INIT_WAIT_BOARD_MS\t90" in code and "static unsigned int init_wait_ms = 10;" in code
    assert "bool warm = icn->warm_valid && icn->supply_was_on;" in f
    assert "wait_ms = warm ? min(READ_ONCE(init_wait_ms), INIT_WAIT_BOARD_MS) : INIT_WAIT_BOARD_MS;" in f
    assert "if (bad && wait_ms < INIT_WAIT_BOARD_MS) {" in f and "icn->warm_valid = !bad;" in f
    pre = code[code.index("static void chipone_atomic_pre_enable("):]
    assert pre.index("icn->supply_was_on = icn->vdd1 && regulator_is_enabled(icn->vdd1) > 0;") < pre.index("regulator_enable(icn->vdd1)")
    a = f[f.index("static void chipone_apply_init_table("):]
    assert a.index("gpiod_set_value(icn->enable_gpio, 0);") < a.index("gpiod_set_value(icn->enable_gpio, 1);") < \
        a.index("chipone_init_table_once(icn, INIT_WAIT_BOARD_MS);")
    assert "if (ret) {\n\t\t\tdiffer++;" in f     # a failed write counts
    assert f.count("dev_info(") == 1 and "registers, %d differ on read-back" in f
    assert re.search(r'else if \(val != icn->init_table\[i \+ 1\]\)\n\t+dev_warn\(icn->dev, "init-table 0x%02x = 0x%02x \(table 0x%02x\) DIFFERS', f)
    assert "if (ret || val != icn->init_table[i + 1])\n\t\t\tdiffer++;" in f


def main():
    a31, a11 = added(open(P31).read()), added(open(P11).read())
    assert "schedule_delayed_work(&tsdata->resume_work, msecs_to_jiffies(300));" in a31
    assert "-\t\tmsleep(300);" in open(P31).read()
    assert "struct delayed_work resume_work;" in a31
    assert "DIFFERS" in a11 and 'dev_info(icn->dev, "init-table 0x%02x = ' not in a11
    n = 0
    kver = re.search(r"KVER=\$\{KVER:-([\d.]+)\}", open(os.path.join(REPO, "mainline", "build.sh")).read()).group(1)
    for k in glob.glob(os.path.join(REPO, "work", "src", "mainline", "linux-" + kver)):    # older trees: older patches
        e = os.path.join(k, "drivers", "input", "touchscreen", "edt-ft5x06.c")
        c = os.path.join(k, "drivers", "gpu", "drm", "bridge", "chipone-icn6211.c")
        if os.path.exists(e) and "resume_work" in open(e).read():
            check_edt(open(e).read())
            n += 1
        if os.path.exists(c) and "chipone_apply_init_table" in open(c).read():
            check_icn(open(c).read())
            n += 1
    print("edt-ft5x06 resume / ICN6211 read-back patch self-test OK (%d patched file(s) checked)" % n)


if __name__ == "__main__":
    main()
