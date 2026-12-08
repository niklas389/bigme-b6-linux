#!/usr/bin/env python3
"""Self-test for initramfs/b6slot.c: status/mark on a file holding a misc image with the B6's
real slot metadata (2026-12-06: suffix _b, A 0x9e, B 0x6f), CRC checked with zlib; set-active from
the state of 2026-12-07 (suffix _b, A 0x9e, B 0x9f): suffix, target priority 15 / tries 7 / successful
kept, the other slot's priority 15 -> 14, nothing else touched, and back."""
import os
import shutil
import subprocess
import tempfile
import zlib

SRC = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "initramfs", "b6slot.c")
META = bytes.fromhex("5f620000" "42434142" "01020000" "9e006f00") + bytes(12)


def image(meta):
    meta = meta[:28] + zlib.crc32(meta[:28]).to_bytes(4, "little")
    return bytes(range(256)) * 8 + meta + b"\xa5" * (0x1000 - 0x800 - 32)


def main():
    if not shutil.which("cc"):
        print("b6slot self-test SKIPPED (no host cc)")
        return
    assert len(META) == 28
    with tempfile.TemporaryDirectory() as t:
        exe, f = os.path.join(t, "b6slot"), os.path.join(t, "para")
        subprocess.run(["cc", "-O1", "-Wall", "-Wextra", "-Werror", "-o", exe, SRC], check=True)
        orig = image(META)
        open(f, "wb").write(orig)
        r = subprocess.run([exe, "-d", f, "status"], capture_output=True, text=True, check=True).stdout
        assert "slot a: priority 14, tries 1, successful 1" in r and "slot b: priority 15, tries 6, successful 0" in r, r
        r = subprocess.run([exe, "-d", f, "-s", "_b", "mark"], capture_output=True, text=True, check=True).stdout
        assert "0x6f -> 0x9f" in r, r
        new = open(f, "rb").read()
        m = new[0x800:0x820]
        assert m[14] == 0x9f and zlib.crc32(m[:28]) == int.from_bytes(m[28:], "little")
        diff = [i for i in range(len(new)) if new[i] != orig[i]]
        assert all(i == 0x80e or 0x81c <= i < 0x820 for i in diff), diff
        r = subprocess.run([exe, "-d", f, "-s", "_b", "mark"], capture_output=True, text=True, check=True).stdout
        assert "already" in r and open(f, "rb").read() == new
        bad = bytearray(orig)
        bad[0x81c] ^= 1                                  # broken CRC: refuse, change nothing
        open(f, "wb").write(bad)
        r = subprocess.run([exe, "-d", f, "-s", "_b", "mark"], capture_output=True, text=True)
        assert r.returncode == 1 and open(f, "rb").read() == bytes(bad), r.stderr
        r = subprocess.run([exe, "-d", f, "bogus"], capture_output=True, text=True)
        assert r.returncode == 2
        # set-active (power menu "Reboot to Android")
        orig = image(bytes.fromhex("5f620000" "42434142" "01020000" "9e009f00") + bytes(12))
        open(f, "wb").write(orig)
        r = subprocess.run([exe, "-d", f, "set-active", "_a"], capture_output=True, text=True, check=True).stdout
        assert "slot a active (0x9e -> 0xff)" in r, r
        new = open(f, "rb").read()
        m = new[0x800:0x820]
        assert m[:2] == b"_a" and m[12] == 0xff and m[14] == 0x9e, m.hex()
        assert zlib.crc32(m[:28]) == int.from_bytes(m[28:], "little")
        diff = [i for i in range(len(new)) if new[i] != orig[i]]
        assert all(i in (0x801, 0x80c, 0x80e) or 0x81c <= i < 0x820 for i in diff), diff
        r = subprocess.run([exe, "-d", f, "status"], capture_output=True, text=True, check=True).stdout
        assert "active suffix _a" in r and "slot a: priority 15, tries 7, successful 1" in r \
            and "slot b: priority 14, tries 1, successful 1" in r, r
        subprocess.run([exe, "-d", f, "set-active", "_b"], capture_output=True, text=True, check=True)
        m = open(f, "rb").read()[0x800:0x820]
        assert m[:2] == b"_b" and m[12] == 0xfe and m[14] == 0xff, m.hex()
        # trial boot (mainline test kernels): tries 1, successful cleared, B untouched at 0xff -> 0xfe
        r = subprocess.run([exe, "-d", f, "set-active", "-t", "1", "_a"], capture_output=True, text=True,
                           check=True).stdout
        assert "slot a active, trial boot (0xfe -> 0x1f)" in r, r
        m = open(f, "rb").read()[0x800:0x820]
        assert m[:2] == b"_a" and m[12] == 0x1f and m[14] == 0xfe, m.hex()
        assert zlib.crc32(m[:28]) == int.from_bytes(m[28:], "little")
        for bad in (["set-active"], ["set-active", "_c"], ["set-active", "_a", "x"], ["status", "_a"],
                    ["set-active", "-t", "0", "_a"], ["set-active", "-t", "8", "_a"], ["set-active", "-t", "_a"]):
            assert subprocess.run([exe, "-d", f, *bad], capture_output=True).returncode == 2, bad
        if shutil.which("aarch64-linux-gnu-gcc"):
            subprocess.run(["aarch64-linux-gnu-gcc", "-static", "-Os", "-Wall", "-Wextra", "-Werror", "-o",
                            os.path.join(t, "arm"), SRC], check=True)
    print("b6slot self-test OK")


if __name__ == "__main__":
    main()
