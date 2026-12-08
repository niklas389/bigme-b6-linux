#!/usr/bin/env python3
"""Self-test for initramfs/b6kms.c (host build): usage errors exit 2 before any device is opened; a missing DRM
device exits 1; a non-DRM file is refused at GETRESOURCES (exit 1); source uses BGR888 (stock RDMA swap) and
probes the connector; frame files with drive data, non-control bits or a wrong size are refused before the
device is opened. Real modesets need the device."""
import os
import shutil
import subprocess
import tempfile

SRC = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "initramfs", "b6kms.c")


def main():
    src = open(SRC).read()
    # stock byte order: RDMA RGB888 + swap = DRM_FORMAT_BGR888; connector probed (count_modes 0 first)
    assert "fb.pixel_format = DRM_FORMAT_BGR888;" in src and "DRM_FORMAT_RGB888" not in src
    assert src.find("c.count_modes = n;") > src.find("xioctl(fd, DRM_IOCTL_MODE_GETCONNECTOR, &c)") > 0
    if not shutil.which("cc"):
        print("b6kms self-test SKIPPED (no host cc)")
        return
    with tempfile.TemporaryDirectory() as t:
        exe = os.path.join(t, "b6kms")
        r = subprocess.run(["cc", "-O1", "-Wall", "-Wextra", "-Werror", "-I/usr/include/libdrm", "-o", exe, SRC],
                           capture_output=True, text=True)
        if r.returncode:
            print("b6kms self-test SKIPPED (no DRM uapi headers on the host)\n" + r.stderr[-300:])
            return
        plain = os.path.join(t, "plain")
        open(plain, "w").write("x")
        import sys
        sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
        import eink_frames as E
        tf = E.template_frame()
        frames = {}
        for name, data in [("tmpl", tf), ("short", tf[:-3]), ("long", tf + b"\0")]:
            frames[name] = os.path.join(t, name)
            open(frames[name], "wb").write(data)
        for name, off, val in [("drive", 3 * 5000 + 1, 0x40), ("b0", 3 * 7, 1), ("bit6", 3 * 9 + 2, 0x48)]:
            d = bytearray(tf)
            d[off] = val
            frames[name] = os.path.join(t, name)
            open(frames[name], "wb").write(d)
        nodev = {"B6KMS_DEV": os.path.join(t, "nope")}
        cases = [
            (("5", frames["tmpl"]), nodev, 1, "No such file"),     # accepted, then no device
            (("5", frames["drive"]), nodev, 2, "drive data"),
            (("5", frames["b0"]), nodev, 2, "drive data"),
            (("5", frames["bit6"]), nodev, 2, "drive data"),
            (("5", frames["short"]), nodev, 2, "exactly"),
            (("5", frames["long"]), nodev, 2, "exactly"),
            (("5", os.path.join(t, "none")), nodev, 1, "No such file"),
            (("5", frames["tmpl"], "x"), nodev, 2, "usage"),
            ((), {}, 2, "usage"),
            (("0",), {}, 2, "usage"),
            (("61",), {}, 2, "usage"),
            (("5s",), {}, 2, "usage"),
            (("5",), {"B6KMS_DEV": os.path.join(t, "nope")}, 1, "No such file"),
            (("5",), {"B6KMS_DEV": plain}, 1, "GETRESOURCES"),
        ]
        for args, env, code, text in cases:
            p = subprocess.run([exe, *args], env=dict(os.environ, **env), capture_output=True, text=True)
            assert p.returncode == code and text in p.stdout + p.stderr, (args, p.returncode, p.stdout + p.stderr)
    print("b6kms self-test OK (%d cases)" % len(cases))


if __name__ == "__main__":
    main()
