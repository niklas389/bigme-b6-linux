#!/usr/bin/env python3
"""Per-chip CPU voltage table for mainline b6-cpufreq from V1's EEM results.

Input: one or more text captures from V1 that contain the stock lines of
/proc/eem/EEM_DET_L/eem_status and /proc/eem/EEM_DET_2L/eem_status, e.g.
  bank = 0, (28500) - (97500, 94375, ...16 values in 10 uV...) - (...)
Bank 0 = L (cpu0-3), bank 1 = 2L = LL (cpu4-7); the HI banks (3, 4) and others are ignored.
Output (stdout or -o FILE): the per-OPP maximum over all captures as MT6357 VPROC steps
(518.75 mV + 6.25 mV * step), one line per cluster, for /etc/b6-cpufreq-volt on the mainline root:
  L s0 .. s15
  LL s0 .. s15
b6-pm adds CPUFREQ_VOLT_MARGIN steps; the kernel refuses values above signoff + 62.5 mV, below 600 mV,
or increasing with the OPP index. The output is per-chip data: keep it out of git.

Usage: b6_eem_table.py CAPTURE [CAPTURE ...] [-o OUT]
"""
import re
import sys

PMIC_BASE_10UV = 51875
PMIC_STEP_10UV = 625
BANKS = {0: "L", 1: "LL"}
LINE = re.compile(r"bank = (\d+), \((-?\d+)\) - \(([\d, ]+)\)")


def parse(text):
    """{cluster: [list of 16-value captures in 10 uV]}"""
    out = {}
    for m in LINE.finditer(text):
        bank = int(m.group(1))
        if bank not in BANKS:
            continue
        vals = [int(v) for v in m.group(3).split(",")]
        if len(vals) != 16:
            raise ValueError("bank %d: %d values, expected 16" % (bank, len(vals)))
        out.setdefault(BANKS[bank], []).append(vals)
    return out


def to_step(v10uv):
    d = v10uv - PMIC_BASE_10UV
    if d < 0 or d % PMIC_STEP_10UV:
        raise ValueError("%d (10 uV) is not a VPROC step" % v10uv)
    return d // PMIC_STEP_10UV


def table(captures):
    lines = []
    for cl in ("L", "LL"):
        caps = captures.get(cl)
        if not caps:
            raise ValueError("no capture for %s" % cl)
        steps = [to_step(max(c[i] for c in caps)) for i in range(16)]
        if any(steps[i] > steps[i - 1] for i in range(1, 16)):
            raise ValueError("%s: voltages increase with the OPP index: %s" % (cl, steps))
        lines.append((cl, steps, len(caps)))
    return lines


def render(lines):
    s = "# b6-cpufreq per-chip VPROC steps (518.75 mV + 6.25 mV * step), max over V1 EEM captures\n"
    for cl, steps, n in lines:
        s += "# %s: %d capture(s), OPP 0 %.2f mV, OPP 15 %.2f mV\n" % (
            cl, n, (PMIC_BASE_10UV + PMIC_STEP_10UV * steps[0]) / 100, (PMIC_BASE_10UV + PMIC_STEP_10UV * steps[15]) / 100)
    for cl, steps, n in lines:
        s += "%s %s\n" % (cl, " ".join(str(x) for x in steps))
    return s


def main(argv):
    out = None
    if "-o" in argv:
        i = argv.index("-o")
        out = argv[i + 1]
        argv = argv[:i] + argv[i + 2:]
    if not argv:
        print(__doc__.strip().splitlines()[-1], file=sys.stderr)
        return 2
    caps = {}
    for f in argv:
        with open(f) as fh:
            for cl, v in parse(fh.read()).items():
                caps.setdefault(cl, []).extend(v)
    s = render(table(caps))
    if out:
        with open(out, "w") as fh:
            fh.write(s)
    else:
        sys.stdout.write(s)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
