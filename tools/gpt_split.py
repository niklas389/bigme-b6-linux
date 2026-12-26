#!/usr/bin/env python3
"""Shrink one GPT partition and add a new partition in the freed space behind it.

Reads the primary GPT (LBA 0..33, protective MBR + header + entries) and the backup GPT (last 33
sectors: entries + header) as raw sector images, changes only the last LBA of the shrunk partition
and one free entry, and writes new primary and backup images with fresh CRCs. All other bytes stay
as they are (disk GUID, partition GUIDs, attributes, entry order).

  gpt_split.py list primary.bin
  gpt_split.py split primary.bin backup.bin --part userdata --keep-mib 15360 --name linux --out DIR
  gpt_split.py regrow primary.bin backup.bin --part userdata --keep-mib 64 --into linux --out DIR

`regrow` shrinks --part to --keep-mib and moves the start of the partition directly behind it (--into) down to the
next 1 MiB boundary, so --into grows backwards over the freed space (its end, GUIDs, type and entry stay; its
data is not moved: the caller re-creates the file system). Only those two LBA fields change.

  gpt_split.py relocate primary.bin backup.bin --part super --keep-mib 4096 --move a,b,c --out DIR
  gpt_split.py growdown primary.bin backup.bin --into linux --out DIR

`relocate` shrinks --part and moves the partitions of --move (all that lie directly behind it, in disk order) down
behind its new end; sizes, GUIDs and entries stay. It prints the copies the caller has to make BEFORE writing the
table. The old places are left as a gap, so the old table stays valid until `growdown` moves the start of --into
down to the end of the partition before it (its data is not moved: the caller re-creates the file system).

`split` writes DIR/primary.new.bin (34 sectors, write at LBA 0) and DIR/backup.new.bin
(33 sectors, write at LBA disk_sectors - 33). The new partition starts on a 1 MiB boundary and ends
where the old partition ended. Python stdlib only.
"""
import argparse
import os
import struct
import sys
import uuid
import zlib

SECTOR = 512
LINUX_FS = uuid.UUID("0fc63daf-8483-4772-8e79-3d69d8477de4")


class GptError(Exception):
    pass


def _crc_header(h, size):
    hh = bytearray(h[:size])
    hh[16:20] = b"\0\0\0\0"
    return zlib.crc32(bytes(hh))


def parse_header(h):
    sig, rev, size, crc, _, cur, alt, first, last = struct.unpack_from("<8sIIIIQQQQ", h)
    ent_lba, n, esz, ecrc = struct.unpack_from("<QIII", h, 72)
    if sig != b"EFI PART" or size < 92 or size > SECTOR or esz != 128:
        raise GptError("not a GPT header")
    if _crc_header(h, size) != crc:
        raise GptError("header CRC mismatch")
    return dict(size=size, cur=cur, alt=alt, first=first, last=last, ent_lba=ent_lba, n=n,
                esz=esz, ecrc=ecrc)


def parse_entries(ents, n):
    out = []
    for i in range(n):
        e = ents[i * 128:(i + 1) * 128]
        if e[:16] == b"\0" * 16:
            continue
        f, l, a = struct.unpack_from("<QQQ", e, 32)
        out.append(dict(index=i, name=e[56:128].decode("utf-16-le").rstrip("\0"), first=f, last=l,
                        attr=a, type=uuid.UUID(bytes_le=e[:16]), guid=uuid.UUID(bytes_le=e[16:32])))
    return out


def load(primary, backup=None):
    """Return (header, entries bytes, parsed entries) after checking both copies agree."""
    if len(primary) < 34 * SECTOR:
        raise GptError("primary image must hold LBA 0..33")
    h = parse_header(primary[SECTOR:2 * SECTOR])
    if h["cur"] != 1 or h["ent_lba"] != 2:
        raise GptError("unexpected primary header location")
    ents = primary[2 * SECTOR:2 * SECTOR + h["n"] * 128]
    if zlib.crc32(ents) != h["ecrc"]:
        raise GptError("primary entries CRC mismatch")
    if backup is not None:
        if len(backup) != 33 * SECTOR:
            raise GptError("backup image must be 33 sectors")
        bh = parse_header(backup[32 * SECTOR:])
        if bh["cur"] != h["alt"] or bh["alt"] != 1 or bh["ent_lba"] != h["alt"] - 32:
            raise GptError("backup header does not match the primary")
        if backup[:h["n"] * 128] != ents:
            raise GptError("backup entries differ from the primary")
    return h, ents, parse_entries(ents, h["n"])


def check_layout(h, parts):
    s = sorted(parts, key=lambda p: p["first"])
    for p in s:
        if not h["first"] <= p["first"] <= p["last"] <= h["last"]:
            raise GptError("partition %s outside the usable range" % p["name"])
    for a, b in zip(s, s[1:]):
        if b["first"] <= a["last"]:
            raise GptError("partitions %s and %s overlap" % (a["name"], b["name"]))
    names = [p["name"] for p in parts]
    if len(set(names)) != len(names):
        raise GptError("duplicate partition names")


def _header_bytes(old, cur, alt, ent_lba, ecrc):
    h = bytearray(old[:SECTOR])
    struct.pack_into("<QQ", h, 24, cur, alt)
    struct.pack_into("<Q", h, 72, ent_lba)
    struct.pack_into("<I", h, 88, ecrc)
    size = struct.unpack_from("<I", h, 12)[0]
    struct.pack_into("<I", h, 16, _crc_header(h, size))
    return bytes(h)


def split(primary, backup, part, keep_mib, name, guid=None, align_mib=1):
    h, ents, parts = load(primary, backup)
    check_layout(h, parts)
    target = [p for p in parts if p["name"] == part]
    if not target:
        raise GptError("no partition named %s" % part)
    if any(p["name"] == name for p in parts):
        raise GptError("partition %s already exists" % name)
    t = target[0]
    align = align_mib * 2048
    new_last = t["first"] + keep_mib * 2048 - 1
    new_first = -(-(new_last + 1) // align) * align
    if new_first > t["last"] or new_last < t["first"]:
        raise GptError("--keep-mib leaves no room for the new partition")
    free = [i for i in range(h["n"]) if ents[i * 128:i * 128 + 16] == b"\0" * 16]
    if not free:
        raise GptError("no free GPT entry")
    e = bytearray(ents)
    struct.pack_into("<Q", e, t["index"] * 128 + 40, new_last)
    idx = free[0]
    enc = name.encode("utf-16-le")
    if len(enc) > 72:
        raise GptError("name too long")
    entry = (LINUX_FS.bytes_le + (guid or uuid.uuid4()).bytes_le +
             struct.pack("<QQQ", new_first, t["last"], 0) + enc.ljust(72, b"\0"))
    e[idx * 128:(idx + 1) * 128] = entry
    e = bytes(e)
    ecrc = zlib.crc32(e)
    old_h = primary[SECTOR:2 * SECTOR]
    new_primary = (primary[:SECTOR] + _header_bytes(old_h, 1, h["alt"], 2, ecrc) + e +
                   primary[2 * SECTOR + len(e):34 * SECTOR])
    new_backup = (e + backup[len(e):32 * SECTOR] +
                  _header_bytes(backup[32 * SECTOR:], h["alt"], 1, h["alt"] - 32, ecrc))
    nh, _, nparts = load(new_primary, new_backup)
    check_layout(nh, nparts)
    # everything except the shrunk end and the new entry must be unchanged
    before = {p["index"]: p for p in parts}
    for p in nparts:
        if p["index"] == idx:
            continue
        q = dict(before[p["index"]])
        if p["index"] == t["index"]:
            q["last"] = new_last
        if p != q:
            raise GptError("unexpected change in entry %d" % p["index"])
    if len(nparts) != len(parts) + 1:
        raise GptError("entry count changed unexpectedly")
    return new_primary, new_backup, dict(index=idx, number=idx + 1, first=new_first, last=t["last"],
                                         shrunk_last=new_last)


def _write(primary, backup, h, e):
    ecrc = zlib.crc32(e)
    old_h = primary[SECTOR:2 * SECTOR]
    new_primary = (primary[:SECTOR] + _header_bytes(old_h, 1, h["alt"], 2, ecrc) + e +
                   primary[2 * SECTOR + len(e):34 * SECTOR])
    new_backup = (e + backup[len(e):32 * SECTOR] +
                  _header_bytes(backup[32 * SECTOR:], h["alt"], 1, h["alt"] - 32, ecrc))
    return new_primary, new_backup


def regrow(primary, backup, part, keep_mib, into, align_mib=1):
    h, ents, parts = load(primary, backup)
    check_layout(h, parts)
    by = {p["name"]: p for p in parts}
    if part not in by or into not in by:
        raise GptError("no partition named %s" % (part if part not in by else into))
    t, g = by[part], by[into]
    s = sorted(parts, key=lambda p: p["first"])
    nxt = [b for a, b in zip(s, s[1:]) if a["name"] == part]
    if not nxt or nxt[0]["name"] != into or g["first"] != t["last"] + 1:
        raise GptError("%s does not start directly behind %s" % (into, part))
    align = align_mib * 2048
    new_last = t["first"] + keep_mib * 2048 - 1
    new_first = -(-(new_last + 1) // align) * align
    new_last = new_first - 1                   # no gap: the shrunk partition ends at the boundary
    if keep_mib < 1 or new_first >= g["first"]:
        raise GptError("--keep-mib frees no space for %s" % into)
    e = bytearray(ents)
    struct.pack_into("<Q", e, t["index"] * 128 + 40, new_last)
    struct.pack_into("<Q", e, g["index"] * 128 + 32, new_first)
    new_primary, new_backup = _write(primary, backup, h, bytes(e))
    nh, _, nparts = load(new_primary, new_backup)
    check_layout(nh, nparts)
    before = {p["index"]: p for p in parts}
    for p in nparts:
        q = dict(before[p["index"]])
        if p["index"] == t["index"]:
            q["last"] = new_last
        if p["index"] == g["index"]:
            q["first"] = new_first
        if p != q:
            raise GptError("unexpected change in entry %d" % p["index"])
    if len(nparts) != len(parts):
        raise GptError("entry count changed unexpectedly")
    return new_primary, new_backup, dict(shrunk_last=new_last, first=new_first, last=g["last"])


def _apply(primary, backup, changes):
    """New images with {index: (first, last)} changed; checks that nothing else did."""
    h, ents, parts = load(primary, backup)
    e = bytearray(ents)
    for i, (f, l) in changes.items():
        struct.pack_into("<QQ", e, i * 128 + 32, f, l)
    out = _write(primary, backup, h, bytes(e))
    nh, _, nparts = load(*out)
    check_layout(nh, nparts)
    want = [dict(p, first=changes[p["index"]][0], last=changes[p["index"]][1]) if p["index"] in changes else p
            for p in parts]
    if nparts != want:
        raise GptError("unexpected change")
    return out


def relocate(primary, backup, part, keep_mib, move):
    """Return (new primary, new backup, [(name, old first, new first, sectors)])."""
    h, _, parts = load(primary, backup)
    check_layout(h, parts)
    s = sorted(parts, key=lambda p: p["first"])
    names = [p["name"] for p in s]
    if part not in names:
        raise GptError("no partition named %s" % part)
    i = names.index(part)
    if not move or names[i + 1:i + 1 + len(move)] != list(move):
        raise GptError("--move must name the partitions directly behind %s in disk order" % part)
    t = s[i]
    pos = t["first"] + keep_mib * 2048
    if keep_mib < 1 or pos > t["last"]:
        raise GptError("--keep-mib does not shrink %s" % part)
    if pos % 2048:
        raise GptError("%s does not start on a 1 MiB boundary" % part)
    changes, copies = {t["index"]: (t["first"], pos - 1)}, []
    for p in s[i + 1:i + 1 + len(move)]:
        n = p["last"] - p["first"] + 1
        if n % 2048:
            raise GptError("%s is not a multiple of 1 MiB" % p["name"])
        changes[p["index"]] = (pos, pos + n - 1)
        copies.append((p["name"], p["first"], pos, n))
        pos += n
    # the copies must fit into the freed space: the old places stay intact as the way back
    if pos - 1 > t["last"]:
        raise GptError("the moved partitions do not fit into the space freed from %s" % part)
    return _apply(primary, backup, changes) + (copies,)


def growdown(primary, backup, into):
    h, _, parts = load(primary, backup)
    check_layout(h, parts)
    s = sorted(parts, key=lambda p: p["first"])
    names = [p["name"] for p in s]
    if into not in names or names.index(into) == 0:
        raise GptError("no partition %s with another one before it" % into)
    g, prev = s[names.index(into)], s[names.index(into) - 1]
    first = -(-(prev["last"] + 1) // 2048) * 2048
    if first >= g["first"]:
        raise GptError("no free space before %s" % into)
    return _apply(primary, backup, {g["index"]: (first, g["last"])}) + (dict(first=first, last=g["last"]),)


def fmt(parts):
    return "\n".join("%3d %-18s %10d %10d %10.1f MiB" % (p["index"] + 1, p["name"], p["first"], p["last"],
                                                         (p["last"] - p["first"] + 1) / 2048)
                     for p in sorted(parts, key=lambda p: p["first"]))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    a = sub.add_parser("list")
    a.add_argument("primary")
    a = sub.add_parser("split")
    a.add_argument("primary")
    a.add_argument("backup")
    a.add_argument("--part", required=True)
    a.add_argument("--keep-mib", type=int, required=True)
    a.add_argument("--name", required=True)
    a.add_argument("--out", required=True)
    a = sub.add_parser("regrow")
    a.add_argument("primary")
    a.add_argument("backup")
    a.add_argument("--part", required=True)
    a.add_argument("--keep-mib", type=int, required=True)
    a.add_argument("--into", required=True)
    a.add_argument("--out", required=True)
    a = sub.add_parser("relocate")
    a.add_argument("primary")
    a.add_argument("backup")
    a.add_argument("--part", required=True)
    a.add_argument("--keep-mib", type=int, required=True)
    a.add_argument("--move", required=True, help="comma-separated, in disk order")
    a.add_argument("--out", required=True)
    a = sub.add_parser("growdown")
    a.add_argument("primary")
    a.add_argument("backup")
    a.add_argument("--into", required=True)
    a.add_argument("--out", required=True)
    args = ap.parse_args()
    primary = open(args.primary, "rb").read()
    if args.cmd == "list":
        _, _, parts = load(primary)
        print(fmt(parts))
        return 0
    backup = open(args.backup, "rb").read()
    if args.cmd in ("relocate", "growdown"):
        if args.cmd == "relocate":
            np_, nb, info = relocate(primary, backup, args.part, args.keep_mib, args.move.split(","))
        else:
            np_, nb, info = growdown(primary, backup, args.into)
        os.makedirs(args.out, exist_ok=True)
        for fn, data in (("primary.new.bin", np_), ("backup.new.bin", nb)):
            with open(os.path.join(args.out, fn), "wb") as f:
                f.write(data)
        if args.cmd == "relocate":
            for c in info:
                print("copy %s %d %d %d" % c)
        else:
            print("%s = LBA %d..%d (%.1f MiB)" % (args.into, info["first"], info["last"],
                                                  (info["last"] - info["first"] + 1) / 2048))
        return 0
    if args.cmd == "regrow":
        np_, nb, info = regrow(primary, backup, args.part, args.keep_mib, args.into)
        os.makedirs(args.out, exist_ok=True)
        for fn, data in (("primary.new.bin", np_), ("backup.new.bin", nb)):
            with open(os.path.join(args.out, fn), "wb") as f:
                f.write(data)
        print("%s: %s now ends at LBA %d; %s = LBA %d..%d (%.1f MiB)" % (
            args.out, args.part, info["shrunk_last"], args.into, info["first"], info["last"],
            (info["last"] - info["first"] + 1) / 2048))
        return 0
    np_, nb, info = split(primary, backup, args.part, args.keep_mib, args.name)
    os.makedirs(args.out, exist_ok=True)
    for fn, data in (("primary.new.bin", np_), ("backup.new.bin", nb)):
        with open(os.path.join(args.out, fn), "wb") as f:
            f.write(data)
    print("%s: %s now ends at LBA %d; new partition %s = entry %d (p%d), LBA %d..%d (%.1f MiB)" % (
        args.out, args.part, info["shrunk_last"], args.name, info["index"], info["number"],
        info["first"], info["last"], (info["last"] - info["first"] + 1) / 2048))
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except GptError as e:
        print("gpt_split: %s" % e, file=sys.stderr)
        sys.exit(1)
