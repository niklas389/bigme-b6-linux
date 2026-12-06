#!/usr/bin/env python3
"""Self-test for rootfs/android-chroot.sh: builds the Android chroot from work/super (skipped
without the dump) and checks the layout: 32-bit ARM linker + fuelgauged + gauge library, 64-bit
linker64 + connsys daemons + property shim, connsys modules and firmware; every NEEDED library of
every ELF resolvable inside the tree (lib for 32-bit, lib64 for 64-bit)."""
import os
import shutil
import subprocess
import tempfile

REPO = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")
SCRIPT = os.path.join(REPO, "rootfs", "android-chroot.sh")
READELF = "aarch64-linux-gnu-readelf"


def needed(path):
    out = subprocess.run([READELF, "-dW", path], capture_output=True, text=True, check=True).stdout
    return [line.split("[")[1].rstrip("]") for line in out.splitlines() if "(NEEDED)" in line]


def main():
    subprocess.run(["bash", "-n", SCRIPT], check=True)
    sup = os.path.join(REPO, "work", "super")
    if not (os.path.isfile(os.path.join(sup, "vendor", "bin", "fuelgauged"))
            and os.path.isdir(os.path.join(sup, "system", "system", "apex")) and shutil.which(READELF)):
        print("android-chroot self-test OK (syntax only; no work/super system+vendor or readelf)")
        return
    with tempfile.TemporaryDirectory() as t:
        out = os.path.join(t, "android")
        subprocess.run(["bash", SCRIPT, out], check=True, capture_output=True)
        linker = os.path.join(out, "system", "bin", "linker")
        h = subprocess.run([READELF, "-h", linker], capture_output=True, text=True, check=True).stdout
        assert "ELF32" in h and "ARM" in h, h
        libdirs = [os.path.join(out, "system", "lib"), os.path.join(out, "vendor", "lib")]
        elfs = [os.path.join(out, "vendor", "bin", "fuelgauged")]
        elfs += [os.path.join(d, f) for d in libdirs for f in os.listdir(d) if f.endswith(".so")]
        for e in elfs:
            for n in needed(e):
                assert any(os.path.isfile(os.path.join(d, n)) for d in libdirs), (e, n)
        linker64 = os.path.join(out, "system", "bin", "linker64")
        h = subprocess.run([READELF, "-h", linker64], capture_output=True, text=True, check=True).stdout
        assert "ELF64" in h and "AArch64" in h, h
        lib64 = [os.path.join(out, "system", "lib64")]
        elfs = [os.path.join(out, "vendor", "bin", b) for b in ("wmt_loader", "wmt_launcher", "wlan_assistant")]
        elfs += [os.path.join(lib64[0], f) for f in os.listdir(lib64[0])]
        for e in elfs:
            for n in needed(e):
                assert any(os.path.isfile(os.path.join(d, n)) for d in lib64), (e, n)
        assert os.path.isfile(os.path.join(lib64[0], "libb6prop.so"))
        for m in ("wmt_drv", "wmt_chrdev_wifi", "wlan_drv_gen4m"):
            assert os.path.isfile(os.path.join(out, "vendor", "lib", "modules", m + ".ko")), m
        assert os.path.isfile(os.path.join(out, "vendor", "firmware", "WIFI_RAM_CODE_soc1_0_1_1.bin"))
        for d in ("dev", "proc", "sys", "mnt/vendor/nvcfg/fg", "data/vendor"):
            assert os.path.isdir(os.path.join(out, d)), d
    print("android-chroot self-test OK")


if __name__ == "__main__":
    main()
