#!/usr/bin/env python3
"""Self-tests for repack_boot.py and mkcpio.py.

repack_boot: a no-op repack must reproduce the template byte-for-byte
(the real stock boot_a.bin also reproduces exactly, incl. the SHA-1 id).
mkcpio: output must be a valid newc archive (checked with `cpio -t` if present,
otherwise by parsing)."""
import gzip
import os
import shutil
import struct
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import test_bootimg_extract as tb  # noqa: E402  (reuse synthetic image builder pieces)

TOOLS = os.path.join(HERE, "..")
PS = 2048


def synthetic_boot(path):
    kernel = gzip.compress(b"KERNEL" * 100)
    ramdisk = b"RAMDISK"
    fdt = tb.fdt_blob()
    pg = lambda n: (n + PS - 1) // PS * PS
    hdr = b"ANDROID!" + struct.pack("<10I", len(kernel), 0, len(ramdisk), 0, 0, 0, 0, PS, 2, 0)
    hdr += b"\0" * 16 + b"bootopt=test".ljust(512, b"\0") + b"\0" * 32 + b"\0" * 1024
    hdr += struct.pack("<IQI", 0, 0, 1660) + struct.pack("<IQ", len(fdt), 0)
    import hashlib
    sha = hashlib.sha1()
    for blob in (kernel, ramdisk, b"", b"", fdt):
        sha.update(blob); sha.update(struct.pack("<I", len(blob)))
    hdr = hdr[:576] + sha.digest().ljust(32, b"\0") + hdr[608:]
    data = hdr.ljust(PS, b"\0")
    for blob in (kernel, ramdisk, fdt):
        data += blob.ljust(pg(len(blob)), b"\0")
    open(path, "wb").write(data)
    return data


def parse_newc(data):
    names, i = [], 0
    while True:
        assert data[i:i + 6] == b"070701", f"bad magic at {i}"
        f = [int(data[i + 6 + 8 * k: i + 14 + 8 * k], 16) for k in range(13)]
        ns, fs = f[11], f[6]
        name = data[i + 110: i + 110 + ns - 1].decode()
        i = (i + 110 + ns + 3) & ~3
        i = (i + fs + 3) & ~3
        names.append((name, f[1], (f[9], f[10])))
        if name == "TRAILER!!!":
            return names


def main():
    with tempfile.TemporaryDirectory() as d:
        tpl = os.path.join(d, "boot.img")
        orig = synthetic_boot(tpl)
        out = os.path.join(d, "re.img")
        subprocess.run([sys.executable, os.path.join(TOOLS, "repack_boot.py"), tpl, "-o", out], check=True,
                       capture_output=True)
        assert open(out, "rb").read() == orig, "no-op repack differs"

        root = os.path.join(d, "root")
        os.makedirs(os.path.join(root, "bin"))
        with open(os.path.join(root, "init"), "w") as f:
            f.write("#!/bin/sh\n")
        os.chmod(os.path.join(root, "init"), 0o755)
        os.symlink("busybox", os.path.join(root, "bin", "sh"))
        cpio = os.path.join(d, "initramfs.cpio.gz")
        subprocess.run([sys.executable, os.path.join(TOOLS, "mkcpio.py"), root, "-o", cpio,
                        "--dev", "/dev/console:c:5:1:600"], check=True, capture_output=True)
        entries = {n: (m, r) for n, m, r in parse_newc(gzip.decompress(open(cpio, "rb").read()))}
        assert entries["init"][0] == 0o100755
        assert entries["bin/sh"][0] == 0o120777
        assert entries["dev/console"] == (0o020600, (5, 1))
        assert "dev" in entries
        if shutil.which("cpio"):
            listing = subprocess.run(["cpio", "-t"], input=gzip.decompress(open(cpio, "rb").read()),
                                     capture_output=True, check=True).stdout.decode()
            assert "dev/console" in listing and "init" in listing

        rd = os.path.join(d, "rd.bin")
        open(rd, "wb").write(b"NEWRAMDISK!")
        out2 = os.path.join(d, "re2.img")
        subprocess.run([sys.executable, os.path.join(TOOLS, "repack_boot.py"), tpl, "-o", out2, "--ramdisk", rd,
                        "--append-cmdline", "console=tty0"], check=True, capture_output=True)
        ex = os.path.join(d, "ex")
        subprocess.run([sys.executable, os.path.join(TOOLS, "bootimg_extract.py"), out2, "-o", ex], check=True,
                       capture_output=True)
        assert open(os.path.join(ex, "ramdisk"), "rb").read() == b"NEWRAMDISK!"
        assert open(os.path.join(ex, "cmdline.txt")).read().strip() == "bootopt=test console=tty0"
        assert open(os.path.join(ex, "dtb0.dtb"), "rb").read() == tb.fdt_blob()

        # --dtb (mainline test images): new DTB section and dtb_size, kernel replaced too
        nd = os.path.join(d, "new.dtb")
        newdtb = tb.fdt_blob() + b"\0" * 100
        open(nd, "wb").write(newdtb)
        kf = os.path.join(d, "k.gz")
        open(kf, "wb").write(gzip.compress(b"MAINLINE" * 50))
        out3 = os.path.join(d, "re3.img")
        subprocess.run([sys.executable, os.path.join(TOOLS, "repack_boot.py"), tpl, "-o", out3, "--dtb", nd,
                        "--kernel", kf], check=True, capture_output=True)
        img = open(out3, "rb").read()
        ks, rs = struct.unpack_from("<I", img, 8)[0], struct.unpack_from("<I", img, 16)[0]
        pg = lambda n: (n + PS - 1) // PS * PS
        o = PS + pg(ks) + pg(rs)
        assert struct.unpack_from("<I", img, 1648)[0] == len(newdtb) and img[o:o + len(newdtb)] == newdtb
        assert img[PS:PS + ks] == open(kf, "rb").read()
    print("repack_boot + mkcpio self-test OK")


if __name__ == "__main__":
    main()
