#!/usr/bin/env python3
"""Self-test for tools/eink_stock.py (stock table builders). Synthetic checks always; with the waveform file and
a b6wftab dump present (dumps/waveform.bin, work/re/wf_key, work/device/*_wftab/tables.bin) also byte for byte
against the stock driver's built tables."""
import glob
import os
import sys

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")
sys.path.insert(0, os.path.join(ROOT, "tools"))
import eink_stock as S  # noqa: E402

fails = 0


def check(name, cond):
    global fails
    print(("ok   " if cond else "FAIL ") + name)
    fails += not cond


du = [(n, [bytes(1024)] * n) for n in (53, 45, 16, 10)]
ac = S.auto_clean(du, 0x10)
check("A2 auto clean frame counts (2n/7, floor 4, header m-1)", [h for h, _ in ac] == [14, 11, 3, 3])
check("A2 auto clean writes m frames", [len(f) for _, f in ac] == [15, 12, 4, 4])
t = ac[0][1][0]
check("drive direction: new < old -> 1, new > old -> 2, equal -> 0",
      t[31 * 32 + 0] == 1 and t[0 * 32 + 31] == 2 and t[5 * 32 + 5] == 0)
fr = ac[0][1]
check("full swing drives every played frame, small steps stop early, unplayed last frame empty",
      fr[-2][31 * 32] == 1 and fr[1][1 * 32] == 0 and not any(fr[-1]))
dc = S.auto_clean(du, 2)
check("DU auto clean frame counts (70 %, floor 7, header m-1)", [h for h, _ in dc] == [36, 30, 10, 6])
a4 = S.auto_clean_4bit(du, 0x11)
check("4 bit tables: 256-byte frames, same counts", [h for h, _ in a4] == [14, 11, 3, 3]
      and len(a4[0][1][0]) == 256 and a4[0][1][0][15 * 16] == 1 and a4[0][1][0][15] == 2)
d3 = S.du3(du)
check("DU3 frame counts (3n/5 + 1, floor 4)", [h for h, _ in d3] == [32, 28, 10, 7])
check("DU3 drives 0->30 and 30->0 for all but the last frame",
      d3[0][1][-2][0 * 32 + 30] == 2 and d3[0][1][-2][30 * 32] == 1 and d3[0][1][-1][30 * 32] == 0)
gc = [(2, [bytes(range(256)) * 4, bytes([7]) * 1024])]
g = S.glx16(gc)
check("GLX16: even diagonal 0, odd diagonal = cell left of it",
      g[0][1][0][2 * 32 + 2] == 0 and g[0][1][0][3 * 32 + 3] == (3 * 32 + 2) % 256 and g[0][1][1][33] == 7)
check("GLX16 keeps the rest", g[0][1][0][3 * 32 + 4] == (3 * 32 + 4) % 256)

wf, key = os.path.join(ROOT, "dumps", "waveform.bin"), os.path.join(ROOT, "work", "re", "wf_key")
dumps = sorted(glob.glob(os.path.join(ROOT, "work", "device", "*_wftab", "tables.bin")))
if os.path.exists(wf) and os.path.exists(key) and dumps:
    check("stock driver tables byte for byte (%s)" % os.path.basename(os.path.dirname(dumps[-1])),
          S.main(["tables", dumps[-1], "--wf", wf, "--key-file", key]) == 0)
else:
    print("skip stock dump comparison (no waveform file / key / b6wftab dump)")

snapdir = os.path.join(ROOT, "work", "device", "2026-12-13_all2snap")
imgdir = os.path.join(ROOT, "work", "device", "2026-12-13_hdcap")
dmap_path = os.path.join(ROOT, "work", "re", "dither2.bin")
if os.path.isdir(snapdir) and os.path.isdir(imgdir) and os.path.exists(dmap_path):
    for name, bad, n in S.dither_check(snapdir, imgdir, open(dmap_path, "rb").read()):
        check("dither capture %s byte-exact (%d of %d differ)" % (name, bad, n), bad == 0)
else:
    print("skip dither captures (work/device/2026-12-13_all2snap, _hdcap, work/re/dither2.bin)")

sys.exit(1 if fails else 0)
