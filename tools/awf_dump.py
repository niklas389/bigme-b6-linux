#!/usr/bin/env python3
"""Decode the B6 waveform (`waveform` partition or an `.awf` file) as the stock kernel reads it.

Format (docs/eink-driver.md "Waveform format", from the disassembly of decrypt_waveform,
eink_init_waveform_from_lk, get_waveform_data):
  optional MTK partition header (0x200 bytes): u32 magic 0x58881688, u32 payload size, name
  payload:
    0x00       u8  version; 4 or 5 = plain, anything else = obfuscated (see below)
    0x01..7f   name, NUL-terminated (".awf" file name and build date)
    0x80..9f   temperature breakpoints (°C, one byte each, the list ends before a 0 after the first entry)
    0xa0..d7   u32 offsets of the mode blocks, one slot per mode (SLOTS; 0 = not in the file), names from the
               driver's print_wavefile_mode_mapping; modes the driver derives itself (GU16, GU4, auto-clean,
               GLX16, ...) are not stored
  mode block: 32 x u32 offsets (relative to the block) of one table per temperature range (0 = unused)
  table:      u16 frames, u16 frame-count bit width, then `frames` x 1024 bytes:
              byte [old * 32 + new] (5-bit gray levels, 0 = black, 31 = white) = drive in that frame:
              0 none, 1 toward black, 2 toward white
  Obfuscation (only for non-plain files, e.g. OTA `/data/waveform.bin`): byte i ^= key[i % 11] ^ 0x80; the 11-byte
  key is a constant in the stock kernel. It is not part of this repository: pass it with --key-file.

Usage: awf_dump.py FILE [--key-file F] [--json] [--seq BLOCK TEMP OLD NEW]
Output never contains the tables themselves unless --seq asks for one transition; never commit decoded data.
"""
import argparse
import json
import struct
import sys

MTK_MAGIC = 0x58881688
PLAIN_VERSIONS = (4, 5)
FRAME = 1024
SLOTS = ("INIT", "GC16", "GC4", "DU", "A2", "GC16_LOCAL", "GC4_LOCAL", "A2_IN", "A2_OUT",
         "GL16", "GLR16", "GLD16", "GCC16", "GCCU16")


def decrypt(buf, key):
    if len(key) != 11:
        raise ValueError("key must be 11 bytes")
    return bytes(b ^ key[i % 11] ^ 0x80 for i, b in enumerate(buf))


def load(data, key=None):
    """Return the plain payload (MTK header stripped, deobfuscated if needed)."""
    if len(data) >= 8 and struct.unpack_from("<I", data, 0)[0] == MTK_MAGIC:
        size = struct.unpack_from("<I", data, 4)[0]
        data = data[0x200:0x200 + size]
    if data[0] not in PLAIN_VERSIONS:
        if key is None:
            raise ValueError("payload is obfuscated (version byte %d): --key-file needed" % data[0])
        data = decrypt(data, key)
        if data[0] not in PLAIN_VERSIONS:
            raise ValueError("deobfuscation failed (version byte %d)" % data[0])
    return data


def parse(p):
    name = p[1:0x80].split(b"\0", 1)[0].decode("ascii", "replace")
    temps = []
    for i, t in enumerate(p[0x80:0xa0]):
        if i and t == 0:
            break
        temps.append(t)
    blocks = []
    for slot, b in enumerate(struct.unpack_from("<%dI" % len(SLOTS), p, 0xa0)):
        if b:
            tabs = []
            for ti, x in enumerate(struct.unpack_from("<32I", p, b)):
                if not x:
                    continue
                n, bits = struct.unpack_from("<HH", p, b + x)
                if b + x + 4 + n * FRAME > len(p):
                    raise ValueError("table %d of block at %#x runs past the end" % (ti, b))
                tabs.append({"temp_index": ti, "offset": b + x, "frames": n, "bits": bits})
            blocks.append({"slot": SLOTS[slot], "offset": b, "tables": tabs, "kind": classify(p, tabs)})
    return {"version": p[0], "name": name, "temps": temps, "blocks": blocks}


def frames(p, tab):
    o = tab["offset"] + 4
    return [p[o + f * FRAME:o + (f + 1) * FRAME] for f in range(tab["frames"])]


def sequence(p, tab, old, new):
    return [f[old * 32 + new] for f in frames(p, tab)]


def classify(p, tabs):
    """Behaviour of the block (mid temperature table), as a check of the slot name."""
    if not tabs:
        return "empty"
    tab = tabs[len(tabs) // 2]
    seqs = {(o, n): tuple(sequence(p, tab, o, n)) for o in range(32) for n in range(32)}
    if not any(any(v) for v in seqs.values()):
        return "null (no drive)"
    if len(set(seqs.values())) == 1:
        return "one sequence for every transition (INIT-like)"
    same = [o for o in range(32) if any(seqs[(o, o)])]
    unchanged = ("all" if len(same) == 32 else "none" if not same else
                 "all but white" if same == list(range(30)) or same == list(range(31)) else
                 "white only" if same == [31] else "%d levels" % len(same))
    bw = len(set(seqs.values())) <= 3
    return "%s; unchanged pixels driven: %s" % ("black/white only" if bw else "grey levels", unchanged)

def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("file")
    ap.add_argument("--key-file", help="11-byte obfuscation key (raw bytes)")
    ap.add_argument("--json", action="store_true")
    ap.add_argument("--seq", nargs=4, type=int, metavar=("BLOCK", "TEMP", "OLD", "NEW"),
                    help="print one transition: block number, temperature-table number, old/new level 0..31")
    a = ap.parse_args(argv)
    key = open(a.key_file, "rb").read().strip() if a.key_file else None
    p = load(open(a.file, "rb").read(), key)
    info = parse(p)
    if a.seq:
        bi, ti, old, new = a.seq
        tab = info["blocks"][bi]["tables"][ti]
        print("".join(str(v) for v in sequence(p, tab, old, new)))
        return 0
    if a.json:
        print(json.dumps(info, indent=1))
        return 0
    print("version %d  %s" % (info["version"], info["name"]))
    print("temperatures (°C):", " ".join(str(t) for t in info["temps"]))
    for i, b in enumerate(info["blocks"]):
        fr = [t["frames"] for t in b["tables"]]
        print("block %d  %-10s @%#09x  %2d temps  frames %s..%s  %s"
              % (i, b["slot"], b["offset"], len(fr), min(fr) if fr else "-", max(fr) if fr else "-", b["kind"]))
    return 0


if __name__ == "__main__":
    sys.exit(main())
