#!/usr/bin/env python3
"""Static self-test for mainline/drivers/b6-epd-pmic.c (a kernel driver cannot run on the host; the kernel build
compiles it). Checks the safety properties of docs/m4-display-safety.md R2/R3/R4/R11/R12 in the source:
stock register values and order, VCOM never with PROG, the only ENABLE values 0xaf/0x6f, the window cap,
the power-on order (registers verified -> window armed -> ENABLE -> PG -> VCOM_CTRL), every rails-on path behind
CONFIG_B6_EPD_PMIC_POWER, GPIO-only panic/timer paths, and probe without power-on."""
import os
import re
import sys

SRC = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "mainline", "drivers", "b6-epd-pmic.c")



def unguarded(code):
    """Lines not compiled only with the power option: outside every #if branch whose condition implies
    CONFIG_B6_EPD_PMIC_POWER (#ifdef CONFIG_B6_EPD_PMIC_POWER, #if B6EPD_UAPI, #elif IS_ENABLED(...POWER))."""
    def implies(cond):
        return cond in ("ifdef CONFIG_B6_EPD_PMIC_POWER", "if B6EPD_UAPI",
                        "elif IS_ENABLED(CONFIG_B6_EPD_PMIC_POWER)")
    stack, out = [], []
    for line in code.split("\n"):
        d = line.strip()
        if d.startswith("#if"):
            stack.append(implies(d[1:].split("/*")[0].strip()))
            continue
        if d.startswith("#elif"):
            stack[-1] = implies(d[1:].split("/*")[0].strip())
            continue
        if d.startswith("#else"):
            stack[-1] = False
            continue
        if d.startswith("#endif"):
            stack.pop()
            continue
        if not any(stack):
            out.append(line)
    assert not stack
    return "\n".join(out)

def func(code, name):
    m = re.search(r"\n(?:static )?[\w ]+\*?\b%s\([^)]*\)\n\{(.*?)\n\}\n" % re.escape(name), code, re.S)
    assert m, "function %s not found" % name
    return m.group(1)


def main():
    s = open(SRC).read()
    code = re.sub(r"/\*.*?\*/|//[^\n]*", "", s, flags=re.S)
    fails = 0

    def check(name, cond):
        nonlocal fails
        print(("ok   " if cond else "FAIL ") + name)
        fails += not cond

    regs = dict(re.findall(r"#define (REG_\w+)\s+(0x[0-9a-f]+)", code))
    pairs = re.findall(r"\{ (REG_\w+), (0x[0-9a-f]+|0) \}", code.split("stock_regs[][2] = {")[1].split("};")[0])
    vals = [(int(regs[r], 16), int(v, 16)) for r, v in pairs]
    check("stock register set and order (VADJ, UPSEQ0/1, DWNSEQ0/1, VCOM1, VCOM2)",
          vals == [(0x02, 0x03), (0x09, 0xe1), (0x0a, 0x00), (0x0b, 0x1e), (0x0c, 0x00), (0x03, 0), (0x04, 0)])
    pr = func(code, "power_reg")
    check("VCOM per reader: low 8 bits / bit 8 of the confirmed value, no built-in value left",
          "return e->vcom_steps & 0xff;" in pr and "return (e->vcom_steps >> 8) & 0x01;" in pr
          and "0x1c" not in code and "2840" not in s)
    st = func(code, "vcom_store")
    check("vcom: plausible range, equal to the boot loader's registers, no register write",
          st.index("mv > -VCOM_MIN_MV || mv < -VCOM_MAX_MV") < st.index("e->boot_vcom != -mv / VCOM_STEP_MV")
          < st.index("WRITE_ONCE(e->vcom_steps, e->boot_vcom)") and not re.search(r"\b(wr|rd)\(", st)
          and code.count("vcom_steps, ") == 1 and "vcom_steps =" not in code
          and int(re.search(r"#define VCOM_MIN_MV\s+(\d+)", code).group(1)) >= 500
          and int(re.search(r"#define VCOM_MAX_MV\s+(\d+)", code).group(1)) <= 5110)
    pb = func(code, "b6epd_probe")
    check("the boot loader's VCOM is read at probe, a read error never matches",
          "e->boot_vcom = v < 0 || r < 0 ? -EIO : v | (r & 0x01) << 8;" in pb and code.count("boot_vcom = ") == 1)
    check("engine asks before the first modeset", "return READ_ONCE(e->vcom_steps) ? 0 : -ENODATA;"
          in func(code, "b6_epd_ready"))
    check("VCOM2 value without PROG (bit 6)", all(not (v & 0x40) for r, v in vals if r == 0x04))
    check("wr() refuses VCOM2 with PROG", re.search(r"reg == REG_VCOM2 && \(val & VCOM2_PROG\)\)\s*return -EPERM",
                                                    func(code, "wr")) is not None)
    check("all I2C writes go through wr()", code.count("i2c_smbus_write_byte_data") == 1)
    enable_writes = re.findall(r"wr\(e, REG_ENABLE, (\w+)\)", code)
    check("ENABLE only 0xaf / 0x6f", set(enable_writes) <= {"ENABLE_ON", "ENABLE_OFF"}
          and re.search(r"#define ENABLE_ON\s+0xaf\b", code) and re.search(r"#define ENABLE_OFF\s+0x6f\b", code))
    check("window cap <= 2000 ms", re.search(r"#define WINDOW_MAX_MS\s+(\d+)", code)
          and int(re.search(r"#define WINDOW_MAX_MS\s+(\d+)", code).group(1)) <= 2000
          and "ms > WINDOW_MAX_MS" in func(code, "power_on"))
    check("PG over I2C, stock mask 0x5a, 100 polls of 2 ms",
          re.search(r"#define PG_MASK\s+0x5a", code) and re.search(r"#define PG_POLLS\s+100\b", code)
          and "usleep_range(2000, 2100)" in func(code, "power_on"))
    on = func(code, "power_on")
    order = [on.find(x) for x in ("if (!e->vcom_steps)", "power_reg(e, i)", "wr(e, stock_regs[i][0], want)",
                                  "rd(e, stock_regs[i][0])", "v != want", "hrtimer_start",
                                  "wr(e, REG_ENABLE, ENABLE_ON)", "rd(e, REG_PG)", "gpiod_set_value(e->vcom, 1)")]
    check("power on order: VCOM known, write, verify, arm window, ENABLE, PG, VCOM_CTRL", all(o >= 0 for o in order)
          and order == sorted(order))
    check("temperature 0..50 C checked before power on", on.find("temp < TEMP_MIN || temp > TEMP_MAX")
          < on.find("wr(e, REG_ENABLE, ENABLE_ON)") and re.search(r"#define TEMP_MIN\s+0\b", code)
          and re.search(r"#define TEMP_MAX\s+50\b", code))
    check("every failure goes through off_locked", "fail:\n\toff_locked(e);" in on)
    off = func(code, "off_locked")
    check("off: VCOM_CTRL low before ENABLE 0x6f, WAKEUP low on I2C error",
          0 <= off.find("gpiod_set_value(e->vcom, 0)") < off.find("ENABLE_OFF")
          and "gpiod_set_value(e->wakeup, 0)" in off)
    drop = func(code, "drop_rails_gpio")
    check("GPIO-only drop sets VCOM_CTRL, PWRUP, WAKEUP low", all(
        "gpiod_set_value(e->%s, 0)" % g in drop for g in ("vcom", "pwrup", "wakeup")) and "rd(" not in drop
        and "wr(" not in drop)
    for f in ("b6epd_panic", "window_expired", "b6epd_shutdown"):
        body = func(code, f)
        check("%s: GPIO only (no I2C, no mutex, no sleep)" % f, "drop_rails_gpio(e)" in body and not re.search(
            r"\b(rd|wr|i2c_(?!get_clientdata)\w+|mutex_\w+|msleep|usleep_range)\(", body))
    check("window timer runs in hard IRQ mode", "HRTIMER_MODE_REL_HARD" in on and "HRTIMER_MODE_REL_HARD" in
          func(code, "b6epd_probe"))
    outside = unguarded(code)
    check("rails-on code only under CONFIG_B6_EPD_PMIC_POWER",
          "ENABLE_ON)" not in outside and "gpiod_set_value(e->vcom, 1)" not in outside
          and "misc_register" not in outside)
    probe = func(code, "b6epd_probe")
    check("probe: VCOM_CTRL and PWRUP requested low, WAKEUP high, REVID 0x66 checked",
          '"vcom-ctrl", GPIOD_OUT_LOW' in probe and '"pwrup", GPIOD_OUT_LOW' in probe
          and '"wakeup", GPIOD_OUT_HIGH' in probe and "v != REVID_B6" in probe
          and re.search(r"#define REVID_B6\s+0x66", code))
    on2 = func(code, "power_on")
    check("minimum off time: every power off and trip stamps off_at; ON waits OFF_MIN_MS >= 181 ms before ENABLE",
          "e->off_at = ktime_get();" in func(code, "off_locked")
          and "e->off_at = ktime_get();" in func(code, "window_expired")
          and on2.index("msleep(OFF_MIN_MS - off_ms)") < on2.index("wr(e, REG_ENABLE, ENABLE_ON)")
          and int(re.search(r"#define OFF_MIN_MS\s+(\d+)", code).group(1)) >= 181)
    ext = func(code, "extend")
    check("E4 extend: window <= 2000 ms; only on and not tripped; on-time cap; PG read; re-check trip after cancel",
          "ms < 1 || ms > WINDOW_MAX_MS" in ext and "!e->on || atomic_read(&e->tripped)" in ext
          and "ktime_ms_delta(ktime_get(), e->on_at) + ms > ON_MAX_MS" in ext
          and 'rails_check_locked(e, "before a chained update")' in ext
          and ext.index("hrtimer_cancel(&e->window)") < ext.rindex("atomic_read(&e->tripped)")
          < ext.index("hrtimer_start(&e->window")
          and "ENABLE_ON" not in ext and "gpiod_set_value" not in ext and "wr(" not in ext
          and "e->on_at = ktime_get();" in on2
          and on2.index("e->on_at = ktime_get();") < on2.index("wr(e, REG_ENABLE, ENABLE_ON)")
          and 0 < int(re.search(r"#define ON_MAX_MS\s+(\d+)", code).group(1)) <= 10000)
    # rail check (2026-12-19): reads only (PG, INT1, INT2), at every regular power off and before a window is
    # extended; the flags of an earlier power on are read away before the rails go on
    rc = func(code, "rails_check_locked")
    offl = func(code, "off_locked")
    check("rail check: PG + INT1 + INT2 read only; at power off before the rails go off; old flags cleared at power on",
          all(r in rc for r in ("rd(e, REG_PG)", "rd(e, REG_INT1)", "rd(e, REG_INT2)"))
          and "wr(" not in rc and "gpiod_set_value" not in rc
          and "return pg >= 0 && (pg & PG_MASK) == PG_MASK;" in rc
          and re.search(r"#define REG_INT1\s+0x07", code) and re.search(r"#define REG_INT2\s+0x08", code)
          and offl.index("rails_check_locked(e,") < offl.index("gpiod_set_value(e->vcom, 0)")
          and on2.index("rd(e, REG_INT2);") < on2.index("wr(e, REG_ENABLE, ENABLE_ON)")
          and "READ_ONCE(e->last_rails)" in func(code, "b6_epd_rails"))
    # system sleep (2026-12-20, as stock papyrus_pm_sleep/resume): SLEEP by WAKEUP low, GPIO only, never with the
    # rails on, after the power-down has finished; the resume only raises WAKEUP again and waits for the chip
    sus = func(code, "b6epd_suspend")
    res = func(code, "b6epd_resume")
    check("suspend: refused with the rails on; VCOM_CTRL low, then WAKEUP low; GPIO only; power-down finished first",
          sus.index("if (e->on)") < sus.index("-EBUSY") < sus.index("gpiod_set_value(e->vcom, 0)")
          < sus.index("gpiod_set_value(e->wakeup, 0)") < sus.index("e->slept = true")
          and sus.index("msleep(OFF_MIN_MS - off_ms)") < sus.index("gpiod_set_value(e->wakeup, 0)")
          and "sleep_in_suspend && gpiod_get_value(e->wakeup)" in sus
          and not re.search(r"\b(rd|wr|i2c_\w+)\(", sus) and ", 1)" not in sus
          and "mutex_lock(&e->lock)" in sus and "mutex_unlock(&e->lock)" in sus)
    check("resume: WAKEUP high only after our own SLEEP, 3 ms for the chip; no register access, no other pin",
          res.index("if (e->slept)") < res.index("gpiod_set_value(e->wakeup, 1)") < res.index("usleep_range(3000")
          and res.count("gpiod_set_value") == 1 and not re.search(r"\b(rd|wr|i2c_\w+)\(", res)
          and "mutex_lock(&e->lock)" in res)
    check("sleep ops registered; sleep_in_suspend defaults to on",
          "DEFINE_SIMPLE_DEV_PM_OPS(b6epd_pm_ops, b6epd_suspend, b6epd_resume)" in code
          and ".pm = pm_sleep_ptr(&b6epd_pm_ops)," in code
          and "static bool sleep_in_suspend = true;" in code
          and "module_param(sleep_in_suspend, bool, 0644);" in code)
    check("probe never powers on", "ENABLE_ON" not in probe and "gpiod_set_value(e->vcom, 1)" not in probe)
    check("panic and reboot notifiers registered", "atomic_notifier_chain_register(&panic_notifier_list" in probe
          and "register_reboot_notifier" in probe)
    check("closing the device powers off", "power_off(e)" in func(code, "b6epd_release"))
    check("one opener", "e->owner" in func(code, "b6epd_open") and "-EBUSY" in func(code, "b6epd_open"))
    print("FAILED" if fails else "all passed")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
