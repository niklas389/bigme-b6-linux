#!/usr/bin/env python3
"""Self-test for tools/armv80_check.py: guarded outline atomics vs. unguarded ARMv8.1+ instructions on
objdump text; ELF detection; with aarch64-linux-gnu-gcc/objdump also a real compile (-march=armv8-a+lse:
flagged, -march=armv8-a: clean)."""
import os
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
TOOL = os.path.join(HERE, "..", "armv80_check.py")


def main():
    r = subprocess.run([sys.executable, TOOL, "--selftest"], capture_output=True, text=True)
    assert r.returncode == 0 and "self-test OK" in r.stdout, r
    cc, od = "aarch64-linux-gnu-gcc", "aarch64-linux-gnu-objdump"
    if shutil.which(cc) and shutil.which(od):
        with tempfile.TemporaryDirectory() as t:
            src = os.path.join(t, "a.c")
            open(src, "w").write("int f(int *p) { return __atomic_fetch_add(p, 1, __ATOMIC_SEQ_CST); }\n")
            for march, want in (("armv8-a+lse", 1), ("armv8-a", 0)):
                so = os.path.join(t, "lib%s.so" % march.replace("+", "_"))
                subprocess.run([cc, "-O2", "-shared", "-fPIC", "-mno-outline-atomics", "-march=" + march,
                                "-o", so, src], check=True)
                r = subprocess.run([sys.executable, TOOL, so], capture_output=True, text=True)
                assert r.returncode == want, (march, r.stdout)
            open(os.path.join(t, "notelf"), "w").write("x")
            r = subprocess.run([sys.executable, TOOL, t], capture_output=True, text=True)
            assert "2 ELF files" in r.stdout, r.stdout
    print("armv80_check test OK")


if __name__ == "__main__":
    main()
