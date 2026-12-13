#!/usr/bin/env python3
"""Reference model of the stock e-ink driver's mode pipeline (Bigme B6, stock kernel 4.19).

Source: decompiled driver (work/re, not in git) and read-only traces on V1 (kmod/b6wftab, kmod/b6pathtrace);
spec in docs/eink-driver.md "Stock mode pipeline". Everything here is checked byte for byte against the stock
driver where a dump exists.

Tables the driver builds at waveform load from the file's blocks (all verified 2026-12-13 against a b6wftab dump:
every frame of every temperature range equal):
  auto_clean(du, 0x10)  -> mode 0x10/0x89 with the clean flag (A2 auto clean, 5 bit)   create_auto_clean_data
  auto_clean(du, 2)     -> mode 2 with the clean flag (DU auto clean, 5 bit)
  auto_clean_4bit(du, 0x11) -> mode 0x11 (A2 auto clean, 4 bit)                       create_auto_clean_data_4bit
  auto_clean_4bit(du, 3)    -> mode 3 (DU auto clean, 4 bit)
  du3(du)               -> mode 0x90 with the clean flag                               create_auto_clean_du3_data
  glx16(gc16)           -> mode 0x21 (HD)                                              create_glx16_data
"du" is the file's DU block, "gc16" its GC16 block, each a list of (frames, [1024-byte frame, ...]) per
temperature range. Frame byte [old * 32 + new] (4 bit tables: [old * 16 + new], 256 bytes) is the drive:
0 none, 1 towards black, 2 towards white.

Usage:
  eink_stock.py tables DUMP --wf FILE [--key-file K]   compare the built tables with a b6wftab dump
"""
import argparse
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import awf_dump as A  # noqa: E402

# B6 driver configuration, as the built tables show (2026-12-13): max fps 15, auto clean v4, small panel
FPS15 = True
AUTO_CLEAN_V4 = True
SMALL_PANEL = True


def _delt_q(a, b, n):
    q = ((a - b) * n + 15) // 30
    return n - 1 if n <= q + 1 else q


def _delt_q4(a, b, n):
    q = ((a - b) * n + 7) >> 4
    return n - 1 if n <= q + 1 else q


def _clean_frames(n, kind):
    """Frame count of a built auto-clean table from the DU table's n (B6 branch: fps 15, not a colour panel)."""
    if kind in (0x10, 0x11):
        m = (2 * n) // 7
        floor = 5 if AUTO_CLEAN_V4 and not SMALL_PANEL else 4
    else:
        m = (n * 70) // 100
        floor = 7
    return max(m, floor)


def auto_clean(du, kind):
    """create_auto_clean_data(kind) for kind 0x10 or 2. Returns [(header_frames, frames)]; the builder writes
    m frames and the header says m - 1 (fps 15 with auto clean v4), so the last frame is never played."""
    out = []
    for n, _ in du:
        m = _clean_frames(n, kind)
        frames = []
        for f in range(m):
            t = bytearray(1024)
            for a in range(32):
                for b in range(32):
                    q, v = (_delt_q(a, b, m), 1) if b < a else (_delt_q(b, a, m), 2)
                    t[a * 32 + b] = 0 if q <= f else v
            frames.append(bytes(t))
        out.append((m - 1 if FPS15 and AUTO_CLEAN_V4 else m, frames))
    return out


def auto_clean_4bit(du, kind):
    """create_auto_clean_data_4bit(kind) for kind 0x11 or 3; 256-byte frames [old * 16 + new]."""
    out = []
    for n, _ in du:
        m = _clean_frames(n, kind)
        frames = []
        for f in range(m):
            t = bytearray(256)
            for a in range(16):
                for b in range(16):
                    q, v = (_delt_q4(a, b, m), 1) if b < a else (_delt_q4(b, a, m), 2)
                    t[a * 16 + b] = 0 if q <= f else v
            frames.append(bytes(t))
        out.append((m - 1 if FPS15 and AUTO_CLEAN_V4 else m, frames))
    return out


def _delt_q_du3(a, b, n, n_du):
    r = n - 1
    if (a, b) in ((0, 30), (30, 0)):
        u = r
    elif (a, b) in ((1, 1), (31, 31)):
        u = (n_du * 6 - 6) // 5 - r
    elif (a, b) in ((3, 3), (29, 29)) or (a in (0, 30) and b == 14) or (a == 14 and b in (0, 30)):
        u = (n * 3) >> 3
    else:
        u = 0
    return r if n < u else u


def du3(du):
    """create_auto_clean_du3_data (generic panel branch). The direction of a diagonal cell other than 1/3 and
    29/31 is the one of the cell before it in write order (a decompiled quirk, reproduced as is)."""
    out = []
    v = 0
    for n_du, _ in du:
        n = (n_du * 3) // 5
        n = n + 1 if n > 3 else 4
        frames = []
        for f in range(n):
            t = bytearray(1024)
            for a in range(32):
                for b in range(32):
                    prev = v
                    if b < a:
                        v = 1
                    elif a < b:
                        v = 2
                    else:
                        x = b | 2
                        v = 1 if x == 3 else 2 if x == 0x1f else prev
                    t[a * 32 + b] = 0 if _delt_q_du3(a, b, n, n_du) <= f else v
            frames.append(bytes(t))
        out.append((n, frames))
    return out


def glx16(gc16):
    """create_glx16_data: GC16 with the diagonal changed: (i, i) = 0 for even i, = (i, i - 1) for odd i."""
    out = []
    for n, frames in gc16:
        new = []
        for fr in frames:
            t = bytearray(fr)
            for i in range(32):
                t[i * 32 + i] = t[i * 32 + i - 1] if i & 1 else 0
            new.append(bytes(t))
        out.append((n, new))
    return out


def file_block(p, slot):
    """[(frames, [frame bytes])] of a file block, in temperature-range order."""
    w = A.parse(p)
    blk = [b for b in w["blocks"] if b["slot"] == slot]
    if not blk:
        raise ValueError("no block %s" % slot)
    return [(t["frames"], A.frames(p, t)) for t in blk[0]["tables"]]


def read_dump(data):
    """b6wftab dump -> {(mode, clean): block bytes}."""
    out, p = {}, 0
    while p + 16 <= len(data):
        magic, mode, clean, n = struct.unpack_from("<4sIII", data, p)
        if magic != b"B6WT":
            raise ValueError("bad record at %d" % p)
        out[(mode, clean)] = data[p + 16:p + 16 + n]
        p += 16 + n
    return out


def block_tables(b, fsize=1024):
    """Driver block (32 offsets, per offset u16 frames, u16, frames) -> [(header frames, [frame bytes])]."""
    out = []
    for o in struct.unpack_from("<32I", b, 0):
        if not o:
            break
        n = struct.unpack_from("<H", b, o)[0]
        out.append((n, [b[o + 4 + f * fsize:o + 4 + (f + 1) * fsize] for f in range(n)]))
    return out


def compare(built, ref, fsize):
    """(equal, differ) frame counts and header mismatches of built vs the driver block ref."""
    got = block_tables(ref, fsize)
    eq = df = hdr = 0
    for (hn, frames), (rn, rframes) in zip(built, got):
        hdr += hn != rn
        for f in range(min(hn, rn)):
            if frames[f] == rframes[f]:
                eq += 1
            else:
                df += 1
    return eq, df, hdr + abs(len(built) - len(got))


def cmd_tables(a):
    key = open(a.key_file, "rb").read() if a.key_file else None
    p = A.load(open(a.wf, "rb").read(), key)
    du, gc16 = file_block(p, "DU"), file_block(p, "GC16")
    d = read_dump(open(a.dump, "rb").read())
    checks = [("file DU = driver mode 2", du, d[(2, 0)], 1024),
              ("file GC16 = driver mode 4", gc16, d[(4, 0)], 1024),
              ("A2 auto clean (0x10, clean)", auto_clean(du, 0x10), d[(0x10, 1)], 1024),
              ("DU auto clean (2, clean)", auto_clean(du, 2), d[(2, 1)], 1024),
              ("A2 auto clean 4 bit (0x11)", auto_clean_4bit(du, 0x11), d[(0x11, 0)], 256),
              ("DU auto clean 4 bit (3)", auto_clean_4bit(du, 3), d[(3, 0)], 256),
              ("DU3 (0x90, clean)", du3(du), d[(0x90, 1)], 1024),
              ("GLX16 (0x21)", glx16(gc16), d[(0x21, 0)], 1024)]
    bad = 0
    for name, built, ref, fs in checks:
        eq, df, hdr = compare(built, ref, fs)
        ok = df == 0 and hdr == 0 and eq > 0
        bad += not ok
        print("%-30s %s  frames equal %d, differ %d, header mismatches %d" % (name, "ok  " if ok else "FAIL", eq,
                                                                              df, hdr))
    return 1 if bad else 0


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    t = sub.add_parser("tables")
    t.add_argument("dump")
    t.add_argument("--wf", required=True)
    t.add_argument("--key-file")
    t.set_defaults(fn=cmd_tables)
    a = ap.parse_args(argv)
    return a.fn(a)


if __name__ == "__main__":
    sys.exit(main())
