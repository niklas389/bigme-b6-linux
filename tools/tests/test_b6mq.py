#!/usr/bin/env python3
"""Self-test for rootfs/umtp/b6mq.c (POSIX message queue shim for umtprd): host build with
-DB6MQ_HOSTTEST (FIFO, flock single instance, send/receive, name checks); aarch64 build exports
exactly the mq_* symbols and needs no libc."""
import os
import shutil
import subprocess
import tempfile

SRC = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "rootfs", "umtp", "b6mq.c")


def main():
    with tempfile.TemporaryDirectory() as t:
        if shutil.which("cc"):
            exe = os.path.join(t, "st")
            subprocess.run(["cc", "-O1", "-Wall", "-Wextra", "-Werror", "-DB6MQ_HOSTTEST",
                            '-DB6MQ_DIR="%s/q."' % t, "-o", exe, SRC], check=True)
            assert "self-test OK" in subprocess.run([exe], check=True, capture_output=True, text=True).stdout
        cc = "aarch64-linux-gnu-gcc"
        if shutil.which(cc):
            so = os.path.join(t, "libb6mq.so")
            subprocess.run([cc, "-O2", "-Wall", "-Wextra", "-Werror", "-fPIC", "-shared", "-nostdlib",
                            "-ffreestanding", "-fvisibility=hidden", "-o", so, SRC], check=True)
            dyn = subprocess.run(["aarch64-linux-gnu-readelf", "--dyn-syms", "-d", so], capture_output=True,
                                 text=True, check=True).stdout
            assert "NEEDED" not in dyn, dyn
            syms = {l.split()[-1] for l in dyn.splitlines() if " FUNC " in l and " GLOBAL " in l}
            assert syms == {"mq_open", "mq_send", "mq_receive", "mq_close", "mq_unlink"}, syms
    print("b6mq self-test OK")


if __name__ == "__main__":
    main()
