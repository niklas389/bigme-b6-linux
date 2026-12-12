#!/usr/bin/env python3
"""Self-test for tools/b6_eem_table.py with synthetic EEM captures (no per-chip data)."""
import os
import subprocess
import sys
import tempfile

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
import b6_eem_table as t  # noqa: E402


def line(bank, steps, temp=28500):
    vals = ", ".join(str(51875 + 625 * s) for s in steps)
    return "bank = %d, (%d) - (%s) - (1, 2, 3)\n" % (bank, temp, vals)


def main():
    n = 0
    a_l = [70 - 3 * i for i in range(16)]
    a_ll = [66 - 3 * i for i in range(16)]
    b_l = list(a_l)
    b_l[3] += 1            # second boot one step higher at OPP 3
    c1 = "[x]\n" + line(0, a_l) + line(1, a_ll) + line(3, [0] * 16) + line(4, [0] * 16)
    c2 = line(0, b_l, 31300) + line(1, a_ll, 31500)
    caps = {}
    for c in (c1, c2):
        for k, v in t.parse(c).items():
            caps.setdefault(k, []).extend(v)
    assert sorted(caps) == ["L", "LL"] and len(caps["L"]) == 2
    lines = t.table(caps)
    assert lines[0][1][3] == a_l[3] + 1 and lines[0][1][4] == a_l[4] and lines[1][1] == a_ll
    n += 1
    s = t.render(lines)
    body = [l for l in s.splitlines() if not l.startswith("#")]
    assert body == ["L " + " ".join(map(str, lines[0][1])), "LL " + " ".join(map(str, a_ll))], body
    # format matches what b6-pm accepts
    import re
    assert all(re.fullmatch(r"(L|LL)( [0-9]+){16}", l) for l in body)
    n += 1
    for bad in (line(0, a_l[:15] + [a_l[14] + 1]) + line(1, a_ll),     # increasing
                line(0, a_l)):                                          # LL missing
        try:
            t.table(t.parse(bad))
        except ValueError:
            n += 1
        else:
            raise AssertionError("accepted: " + bad)
    try:
        t.to_step(51875 + 300)
    except ValueError:
        n += 1
    else:
        raise AssertionError("non-step value accepted")
    assert t.to_step(97500) == 73 and t.to_step(61250) == 15    # V1 figures quoted in docs (975 / 612.5 mV)
    n += 1
    with tempfile.TemporaryDirectory() as d:
        f1, f2, o = (os.path.join(d, x) for x in ("a", "b", "out"))
        open(f1, "w").write(c1)
        open(f2, "w").write(c2)
        tool = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "b6_eem_table.py")
        r = subprocess.run([sys.executable, tool, f1, f2, "-o", o], capture_output=True, text=True)
        assert r.returncode == 0 and open(o).read() == s, r
        n += 1
    print("b6_eem_table self-test OK (%d checks)" % n)
    return 0


if __name__ == "__main__":
    sys.exit(main())
