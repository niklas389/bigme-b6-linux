#!/usr/bin/env python3
"""Decode a b6wmttrace events file (kmod/b6wmttrace, docs/wifi-mainline.md W2) into WMT packets.

TX: every mtk_wcn_btif_write is one STP frame (4-byte header: sync|seq|ack, type<<4|len_hi, len_lo, sum;
payload; 2-byte CRC) or, during a PDA patch download, a raw chunk. RX bytes arrive in pieces and are
reassembled. ACK-only frames (length 0) are dropped. Truncated entries (the trace keeps 96 bytes) print
as "raw"/"big" with their length.

Usage: wmt_decode.py events.txt        -> "<s> TX|RX <WMT packet hex>  <name>"
"""
import re
import sys

NAMES = {
    (0x01, None): "PATCH (PDA config / download)",
    (0x02, 0x10): "CONFIG 0x10",
    (0x02, 0x11): "SET_CHIP_ID",
    (0x02, 0x12): "QUERY_A_DIE",
    (0x03, 0x01): "PSM sleep",
    (0x03, 0x02): "PSM host awake",
    (0x04, 0x03): "SET_STP",
    (0x04, 0x04): "QUERY_STP",
    (0x05, 0x02): "STRAP_CONF FM_COMM",
    (0x07, 0x04): "RESET",
    (0x08, 0x02): "REG_READ",
    (0x10, None): "COEX setting",
    (0x14, 0x01): "RF_CALIBRATION start",
    (0x14, 0x03): "RF_CALIBRATION get",
    (0xF0, None): "TIME/misc 0xf0",
}
LINE = re.compile(r"(\d+) (TX|RX) .*?len (\d+) \| ([0-9a-f ]+?)( <-|$)")


def name(p):
    if len(p) < 4 or p[0] not in (1, 2):
        return ""
    if p[0] == 2:                       # event: opcode, length, status (sub-command not repeated reliably)
        return "evt op 0x%02x status %d" % (p[1], p[4]) if len(p) > 4 else "evt op 0x%02x" % p[1]
    sub = p[4] if len(p) > 4 else None
    return NAMES.get((p[1], sub)) or NAMES.get((p[1], None), "op 0x%02x" % p[1])


def frames(buf):
    """split a byte string into STP payloads; returns (payloads, rest)"""
    out = []
    while len(buf) >= 4:
        n = ((buf[1] & 0xF) << 8) | buf[2]
        if n == 0:
            buf = buf[4:]
            continue
        if len(buf) < 4 + n + 2:
            break
        out.append(buf[4:4 + n])
        buf = buf[4 + n + 2:]
    return out, buf


def decode(lines):
    t0, rx, out = None, b"", []
    for line in lines:
        m = LINE.match(line.strip())
        if not m:
            continue
        ns, d, n, b = int(m.group(1)), m.group(2), int(m.group(3)), bytes.fromhex(m.group(4))
        t0 = ns if t0 is None else t0
        t = (ns - t0) / 1e9
        if n > len(b):
            out.append((t, d, None, n, b[:16]))
            if d == "RX":
                rx = b""
            continue
        if d == "TX":
            ps, _ = frames(b)
        else:
            ps, rx = frames(rx + b)
        for p in ps:
            out.append((t, d, p, len(p), p))
    return out


def main():
    for t, d, p, n, b in decode(open(sys.argv[1])):
        if p is None:
            print("%8.3f %s %s len %d  %s ..." % (t, d, "raw" if d == "TX" else "big", n, b.hex(" ")))
        else:
            print("%8.3f %s %-48s %s" % (t, d, p.hex(" ")[:48], name(p)))


if __name__ == "__main__":
    main()
