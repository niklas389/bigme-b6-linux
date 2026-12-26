#!/usr/bin/env python3
"""Self-test for tools/gpt_split.py on a synthetic GPT shaped like the B6 tail
(..., userdata, otp, flashinfo; unaligned otp; zero disk GUID). Cross-checks with sfdisk if present."""
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import uuid
import zlib

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
import gpt_split as g  # noqa: E402

DISK = 2 * 1024 * 1024 * 2         # 2 GiB in sectors
BASIC = uuid.UUID("ebd0a0a2-b9e5-4433-87c0-68b6b72699c7")


def make_gpt(parts=None):
    parts = parts or [("boot_a", 2048, 67583), ("userdata", 67584, DISK - 40000 - 1),
             ("otp", DISK - 40000, DISK - 20001), ("flashinfo", DISK - 20000, DISK - 34)]
    ents = bytearray(128 * 128)
    for i, (n, f, l) in enumerate(parts):
        ents[i * 128:(i + 1) * 128] = (BASIC.bytes_le + uuid.uuid4().bytes_le + struct.pack("<QQQ", f, l, 0) +
                                       n.encode("utf-16-le").ljust(72, b"\0"))
    ents = bytes(ents)

    def hdr(cur, alt, ent):
        h = bytearray(struct.pack("<8sIIIIQQQQ16sQIII", b"EFI PART", 0x10000, 92, 0, 0, cur, alt, 34,
                                  DISK - 34, b"\0" * 16, ent, 128, 128, zlib.crc32(ents)))
        struct.pack_into("<I", h, 16, zlib.crc32(bytes(h)))
        return bytes(h).ljust(512, b"\0")
    mbr = bytearray(512)
    mbr[446:462] = struct.pack("<B3sB3sII", 0, b"\x00\x02\x00", 0xEE, b"\xff\xff\xff", 1, DISK - 1)
    mbr[510:512] = b"\x55\xaa"
    primary = bytes(mbr) + hdr(1, DISK - 1, 2) + ents
    backup = ents + hdr(DISK - 1, 1, DISK - 33)
    return primary, backup


def main():
    primary, backup = make_gpt()
    np_, nb, info = g.split(primary, backup, "userdata", 512, "linux")
    assert len(np_) == 34 * 512 and len(nb) == 33 * 512
    h, _, parts = g.load(np_, nb)
    by = {p["name"]: p for p in parts}
    assert by["userdata"]["first"] == 67584 and by["userdata"]["last"] == 67584 + 512 * 2048 - 1
    assert by["linux"]["first"] == 67584 + 512 * 2048 and by["linux"]["first"] % 2048 == 0
    assert by["linux"]["last"] == DISK - 40001 and by["linux"]["type"] == g.LINUX_FS
    assert by["linux"]["index"] == 4 and info["number"] == 5
    assert by["otp"]["first"] == DISK - 40000 and by["flashinfo"]["last"] == DISK - 34
    assert np_[:512] == primary[:512]                                   # protective MBR untouched
    assert np_[512 + 56:512 + 72] == primary[512 + 56:512 + 72]         # disk GUID untouched
    for bad, msg in ((lambda: g.split(primary, backup, "userdata", 512, "otp"), "exists"),
                     (lambda: g.split(primary, backup, "userdata", 10 ** 6, "x"), "no room"),
                     (lambda: g.split(primary, backup, "nope", 1, "x"), "no partition"),
                     (lambda: g.split(primary[:600] + b"\1" + primary[601:], backup, "userdata", 1, "x"), "CRC"),
                     (lambda: g.split(primary, backup[:100] + b"\1" + backup[101:], "userdata", 1, "x"),
                      "differ")):
        try:
            bad()
        except g.GptError as e:
            assert msg in str(e), (msg, e)
        else:
            raise AssertionError("no error for: " + msg)
    if shutil.which("sfdisk"):
        with tempfile.TemporaryDirectory() as t:
            img = os.path.join(t, "disk.img")
            with open(img, "wb") as f:
                f.truncate(DISK * 512)
                f.write(np_)
                f.seek((DISK - 33) * 512)
                f.write(nb)
            v = subprocess.run(["sfdisk", "--verify", img], capture_output=True, text=True)
            d = subprocess.run(["sfdisk", "-d", img], capture_output=True, text=True, check=True).stdout
            assert 'name="linux"' in d and "0FC63DAF-8483-4772-8E79-3D69D8477DE4" in d, d
            assert v.returncode == 0 and "No errors detected" in v.stdout, v.stdout + v.stderr
    # regrow (2026-12-13 merge): userdata to 64 MiB, linux grows backwards to the boundary behind it
    rp, rb, ri = g.regrow(np_, nb, "userdata", 64, "linux")
    _, _, rparts = g.load(rp, rb)
    rby = {p["name"]: p for p in rparts}
    assert rby["userdata"]["first"] == 67584 and rby["userdata"]["last"] == 67584 + 64 * 2048 - 1
    assert rby["linux"]["first"] == 67584 + 64 * 2048 and rby["linux"]["last"] == by["linux"]["last"]
    assert rby["linux"]["guid"] == by["linux"]["guid"] and rby["linux"]["index"] == by["linux"]["index"]
    assert rby["otp"] == by["otp"] and rby["boot_a"] == by["boot_a"] and rp[:512] == np_[:512]
    assert ri["first"] == rby["linux"]["first"]
    for bad, msg in ((lambda: g.regrow(np_, nb, "userdata", 512, "linux"), "frees no space"),
                     (lambda: g.regrow(np_, nb, "boot_a", 1, "linux"), "directly behind"),
                     (lambda: g.regrow(np_, nb, "userdata", 64, "nope"), "no partition")):
        try:
            bad()
        except g.GptError as e:
            assert msg in str(e), (msg, e)
        else:
            raise AssertionError("no error for: " + msg)
    if shutil.which("sfdisk"):
        with tempfile.TemporaryDirectory() as t:
            img = os.path.join(t, "disk.img")
            with open(img, "wb") as f:
                f.truncate(DISK * 512)
                f.write(rp)
                f.seek((DISK - 33) * 512)
                f.write(rb)
            v = subprocess.run(["sfdisk", "--verify", img], capture_output=True, text=True)
            assert v.returncode == 0 and "No errors detected" in v.stdout, v.stdout + v.stderr
    # relocate + growdown (2026-12-26): shrink super, move the small partitions down behind it, then grow linux
    tail = [("super", 2048, 2048 + 1024 * 2048 - 1)]
    for n, mib in (("vbmeta_b", 8), ("vcom", 8), ("userdata", 64)):
        tail.append((n, tail[-1][2] + 1, tail[-1][2] + mib * 2048))
    tail += [("linux", tail[-1][2] + 1, DISK - 40001), ("otp", DISK - 40000, DISK - 20001)]
    p0, b0 = make_gpt(tail)
    old = {p["name"]: p for p in g.load(p0, b0)[2]}
    move = ["vbmeta_b", "vcom", "userdata"]
    p1, b1, copies = g.relocate(p0, b0, "super", 256, move)
    one = {p["name"]: p for p in g.load(p1, b1)[2]}
    assert one["super"]["first"] == 2048 and one["super"]["last"] == 2048 + 256 * 2048 - 1
    assert [c[0] for c in copies] == move
    for n, frm, to, cnt in copies:
        assert frm == old[n]["first"] and to == one[n]["first"] and cnt == one[n]["last"] - to + 1
        assert cnt == old[n]["last"] - frm + 1 and one[n]["guid"] == old[n]["guid"]
        assert to > one["super"]["last"] and to + cnt - 1 <= old["super"]["last"]   # old places stay intact
    assert one["linux"] == old["linux"] and one["otp"] == old["otp"] and p1[:512] == p0[:512]
    p2, b2, gi = g.growdown(p1, b1, "linux")
    two = {p["name"]: p for p in g.load(p2, b2)[2]}
    assert two["linux"]["first"] == one["userdata"]["last"] + 1 == gi["first"]
    assert two["linux"]["last"] == old["linux"]["last"] and two["linux"]["guid"] == old["linux"]["guid"]
    assert all(two[n] == one[n] for n in two if n != "linux")
    for bad, msg in ((lambda: g.relocate(p0, b0, "super", 256, ["vcom"]), "directly behind"),
                     (lambda: g.relocate(p0, b0, "super", 256, ["vbmeta_b", "userdata"]), "directly behind"),
                     (lambda: g.relocate(p0, b0, "super", 1000, move), "do not fit"),
                     (lambda: g.relocate(p0, b0, "super", 1024, move), "does not shrink"),
                     (lambda: g.relocate(p0, b0, "nope", 1, move), "no partition"),
                     (lambda: g.growdown(p0, b0, "linux"), "no free space"),
                     (lambda: g.growdown(p0, b0, "nope"), "no partition")):
        try:
            bad()
        except g.GptError as e:
            assert msg in str(e), (msg, e)
        else:
            raise AssertionError("no error for: " + msg)
    print("gpt_split self-test OK")


if __name__ == "__main__":
    main()
