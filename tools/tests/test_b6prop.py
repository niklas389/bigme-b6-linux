#!/usr/bin/env python3
"""Self-test for rootfs/android/b6prop.c (Android property shim): host build with libc syscalls and
a temporary property file; then the aarch64 freestanding build (skipped without the cross compiler):
no NEEDED libraries, no undefined symbols, property_get/property_set exported."""
import os
import shutil
import subprocess
import sys
import tempfile

SRC = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "rootfs", "android", "b6prop.c")


def main():
    with tempfile.TemporaryDirectory() as t:
        if shutil.which("cc"):
            exe = os.path.join(t, "b6prop")
            subprocess.run(["cc", "-std=gnu11", "-O1", "-Wall", "-Wextra", "-Werror", "-DB6PROP_HOSTTEST",
                            '-DB6PROP_PATH="%s"' % os.path.join(t, "props"), "-o", exe, SRC], check=True)
            out = subprocess.run([exe], check=True, capture_output=True, text=True).stdout
            assert "self-test OK" in out, out
        if shutil.which("aarch64-linux-gnu-gcc"):
            so = os.path.join(t, "libb6prop.so")
            subprocess.run(["aarch64-linux-gnu-gcc", "-std=gnu11", "-O2", "-Wall", "-Wextra", "-Werror", "-fPIC",
                            "-shared", "-nostdlib", "-ffreestanding", "-fno-tree-loop-distribute-patterns",
                            "-fvisibility=hidden", "-o", so, SRC], check=True)
            dyn = subprocess.run(["aarch64-linux-gnu-readelf", "-dW", "--dyn-syms", so], check=True,
                                 capture_output=True, text=True).stdout
            assert "(NEEDED)" not in dyn, dyn
            und = [l for l in dyn.splitlines() if " UND " in l and l.split()[-1] not in ("UND", "0")]
            assert not und, und
            assert " property_get" in dyn and " property_set" in dyn, dyn
    print("b6prop self-test OK")


if __name__ == "__main__":
    sys.exit(main())
