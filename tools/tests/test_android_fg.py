#!/usr/bin/env python3
"""Self-test for rootfs/android-fg.sh: builds the fuelgauged chroot from work/super (skipped
without the dump) and checks the layout: 32-bit ARM linker, daemon and gauge library present,
every NEEDED library of every ELF in the tree resolvable inside the tree."""
import os
import shutil
import subprocess
import tempfile

REPO = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")
SCRIPT = os.path.join(REPO, "rootfs", "android-fg.sh")
READELF = "aarch64-linux-gnu-readelf"


def needed(path):
    out = subprocess.run([READELF, "-dW", path], capture_output=True, text=True, check=True).stdout
    return [line.split("[")[1].rstrip("]") for line in out.splitlines() if "(NEEDED)" in line]


def main():
    subprocess.run(["bash", "-n", SCRIPT], check=True)
    sup = os.path.join(REPO, "work", "super")
    if not (os.path.isfile(os.path.join(sup, "vendor", "bin", "fuelgauged"))
            and os.path.isdir(os.path.join(sup, "system", "system", "apex")) and shutil.which(READELF)):
        print("android-fg self-test OK (syntax only; no work/super system+vendor or readelf)")
        return
    with tempfile.TemporaryDirectory() as t:
        out = os.path.join(t, "android")
        subprocess.run(["bash", SCRIPT, out], check=True, capture_output=True)
        linker = os.path.join(out, "system", "bin", "linker")
        h = subprocess.run([READELF, "-h", linker], capture_output=True, text=True, check=True).stdout
        assert "ELF32" in h and "ARM" in h, h
        libdirs = [os.path.join(out, "system", "lib"), os.path.join(out, "vendor", "lib")]
        elfs = [os.path.join(out, "vendor", "bin", "fuelgauged")]
        elfs += [os.path.join(d, f) for d in libdirs for f in os.listdir(d)]
        for e in elfs:
            for n in needed(e):
                assert any(os.path.isfile(os.path.join(d, n)) for d in libdirs), (e, n)
        for d in ("dev", "proc", "sys", "mnt/vendor/nvcfg/fg"):
            assert os.path.isdir(os.path.join(out, d)), d
    print("android-fg self-test OK")


if __name__ == "__main__":
    main()
