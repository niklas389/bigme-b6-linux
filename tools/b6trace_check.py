#!/usr/bin/env python3
"""Check frames and events captured by kmod/b6trace against the written spec of the stock e-ink driver
(docs/eink-driver.md "Output path to the panel", "Panel power").

Usage: b6trace_check.py FRAMES [--events EVENTS] [--pgm DIR]
  FRAMES   binary from /sys/kernel/debug/b6trace/frames (32-byte header "B6FR" + buffer per frame)
  EVENTS   text from /sys/kernel/debug/b6trace/events
  --pgm    write each frame's decoded drive map (0 none = grey, 1 black, 2 white, 3 red-flag = 255) as PGM

Per frame it reports: control-byte (byte 2) mismatches against the template computed here, non-zero bytes 0,
the histogram of 2-bit drive values in byte 1 inside the data window, and drive bits outside the window.
Idle frames must be all zero. Frames and decoded maps are panel data from the device: keep them in work/.
"""
import argparse
import os
import struct
import sys

# DT /eink timing (analysis/boot_a-dtb.dts)
T = dict(lsl=18, lbl=12, ldl=362, lel=40, gdck_sta=84, lgonl=288, fsl=1, fbl=4, fdl=1072, fel=12)
HDR = struct.Struct("<4sIIIQII")


def dims(t=T):
    return t["lsl"] + t["lbl"] + t["ldl"] + t["lel"], t["fsl"] + t["fbl"] + t["fdl"] + t["fel"]


def ctrl(y, x, t=T):
    """Control byte (bits 0..5) of clock x in line y, as init_eink_ctrl_data_std builds it (disassembly
    2026-12-08). Signal names are guesses: 0x04 SDLE-like, 0x08 data enable, 0x10 GDCK-like, 0x20 GDSP-like,
    0x02/0x01 enables on line 0."""
    ltl, ftl = dims(t)
    v0 = t["fsl"] + t["fbl"]               # first data line
    v1 = v0 + t["fdl"]                      # end of data lines
    b = 0
    if v0 < y < v1 and x < t["lsl"]:
        b |= 0x04
    if v0 <= y < v1 and t["lsl"] + t["lbl"] <= x < t["lsl"] + t["lbl"] + t["ldl"]:
        b |= 0x08
    if y < v1 and t["lsl"] + t["gdck_sta"] <= x < t["lsl"] + t["gdck_sta"] + t["lgonl"]:
        b |= 0x10
    half = t["lgonl"] >> 1
    if y == 1:
        if x >= t["gdck_sta"] + half:
            b |= 0x20
    elif y >= 2:
        if y < t["fsl"]:
            b |= 0x20
        elif y == 2 and x < ltl - t["gdck_sta"] - half:
            b |= 0x20
    if y == 0:
        edge = t["lsl"] + t["gdck_sta"] + t["lgonl"]
        if x < edge and not (y == v1 and x < t["gdck_sta"]):
            b |= 0x02 | 0x01
    return b


def template(t=T):
    ltl, ftl = dims(t)
    out = bytearray(ltl * ftl)
    for y in range(ftl):
        row = y * ltl
        for x in range(ltl):
            out[row + x] = ctrl(y, x, t)
    return bytes(out)


# The stock driver fills 368 clocks per line (1448 px rounded up to 1472 = 46 x 32), 6 clocks more than the
# data-enable window: those are never latched (trace 2026-12-08). Counted separately as "drive_pad".
PAD_CLOCKS = 6


def drive_window(t=T):
    x0 = t["lsl"] + t["lbl"]
    y0 = t["fsl"] + t["fbl"]
    return x0, x0 + t["ldl"], y0, y0 + t["fdl"]


def check_frame(buf, kind, tmpl, t=T):
    ltl, ftl = dims(t)
    n = ltl * ftl
    if len(buf) < n * 3:
        return {"error": "short frame (%d bytes)" % len(buf)}
    b0, b1, b2 = buf[0:n * 3:3], buf[1:n * 3:3], buf[2:n * 3:3]
    if kind == 1:
        return {"idle_nonzero": sum(1 for v in buf[:n * 3] if v)}
    ctrl_bad = sum(1 for a, b in zip(b2, tmpl) if (a & 0x3f) != b)
    hist = [0, 0, 0, 0]
    outside = pad = 0
    x0, x1, y0, y1 = drive_window(t)
    for y in range(ftl):
        row = b1[y * ltl:(y + 1) * ltl]
        inside_y = y0 <= y < y1
        for x, v in enumerate(row):
            if inside_y and x0 <= x < x1:
                for s in (6, 4, 2, 0):
                    hist[(v >> s) & 3] += 1
            elif v and inside_y and x1 <= x < x1 + PAD_CLOCKS:
                pad += 1
            elif v:
                outside += 1
    return {"ctrl_mismatch": ctrl_bad, "byte0_nonzero": sum(1 for v in b0 if v), "drive_hist": hist,
            "drive_outside": outside, "drive_pad": pad}


def drive_map(buf, t=T):
    """Decoded drive values per panel pixel (row-major, 1448 x 1072 in DSI orientation)."""
    ltl, _ = dims(t)
    x0, x1, y0, y1 = drive_window(t)
    out = bytearray()
    for y in range(y0, y1):
        for x in range(x0, x1):
            v = buf[(y * ltl + x) * 3 + 1]
            out += bytes(((v >> s) & 3) for s in (6, 4, 2, 0))
    return bytes(out)


def read_frames(data):
    o = 0
    while o + HDR.size <= len(data):
        magic, kind, frame, bufid, ns, size, _ = HDR.unpack_from(data, o)
        if magic != b"B6FR":
            raise ValueError("bad frame header at %d" % o)
        yield {"kind": kind, "frame": frame, "buf": bufid, "ns": ns, "data": data[o + HDR.size:o + HDR.size + size]}
        o += HDR.size + size
        # the module stores frames at a fixed stride (header + frame_bytes); skip padding of short frames
        while o < len(data) and data[o:o + 4] != b"B6FR" and o + HDR.size <= len(data):
            nxt = data.find(b"B6FR", o)
            o = nxt if nxt >= 0 else len(data)


def summarize_events(text):
    lines = []
    for l in text.splitlines():
        p = l.split()
        if len(p) >= 2 and p[1] in ("SET", "GET", "PWRREQ", "EPOWER", "PIN", "IDLE", "NOTE"):
            lines.append(l)
    frames = [l for l in text.splitlines() if " FRAME " in l]
    return lines, len(frames)


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("frames")
    ap.add_argument("--events")
    ap.add_argument("--pgm")
    a = ap.parse_args(argv)
    tmpl = template()
    ltl, ftl = dims()
    ok = True
    for f in read_frames(open(a.frames, "rb").read()):
        r = check_frame(f["data"], f["kind"], tmpl)
        print("%s frame %4d buf %2d  %s" % ("IDLE " if f["kind"] else "FRAME", f["frame"], f["buf"], r))
        if f["kind"] == 1:
            ok &= r.get("idle_nonzero", 1) == 0
        else:
            ok &= r.get("ctrl_mismatch", 1) == 0 and r.get("byte0_nonzero", 1) == 0 and r.get("drive_outside", 1) == 0
            ok &= r.get("drive_hist", [0, 0, 0, 1])[3] == 0
        if a.pgm and f["kind"] == 0:
            os.makedirs(a.pgm, exist_ok=True)
            m = drive_map(f["data"])
            px = bytes((128, 0, 255, 200)[v] for v in m)
            x0, x1, y0, y1 = drive_window()
            with open(os.path.join(a.pgm, "frame%04d.pgm" % f["frame"]), "wb") as o:
                o.write(b"P5 %d %d 255\n" % ((x1 - x0) * 4, y1 - y0) + px)
    if a.events:
        ev, nframes = summarize_events(open(a.events).read())
        print("events: %d frames" % nframes)
        for l in ev:
            print("  " + l)
    print("spec check:", "OK" if ok else "MISMATCH")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
