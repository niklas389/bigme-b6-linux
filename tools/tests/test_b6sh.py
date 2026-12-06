#!/usr/bin/env python3
"""Self-test for b6sh.py: a local sh behind a pty pair stands in for the device shell,
once without and once with input echo (the real device echoes). sh runs on pipes with a
relay thread, so it never sees a terminal (no job control)."""
import os
import subprocess
import sys
import tempfile
import threading

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, ".."))
import b6sh  # noqa: E402


def check(echo):
    m, s = os.openpty()
    sh = subprocess.Popen(["sh"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)

    def host_to_sh():
        while True:
            try:
                data = os.read(m, 4096)
            except OSError:
                return
            if echo:
                os.write(m, data)
            sh.stdin.write(data)
            sh.stdin.flush()

    def sh_to_host():
        for line in iter(sh.stdout.readline, b""):
            os.write(m, line.replace(b"\n", b"\r\n"))

    for f in (host_to_sh, sh_to_host):
        threading.Thread(target=f, daemon=True).start()
    try:
        out = b6sh.run(os.ttyname(s), "echo hello; echo err >&2; printf 'a\\nb\\n'", 10)
        assert out == "hello\nerr\na\nb\n", repr(out)
        out = b6sh.run(os.ttyname(s), "sleep 0.1 &", 10)      # trailing & must not break the wrapper
        assert "syntax error" not in out, repr(out)
        with tempfile.TemporaryDirectory() as t:
            src, dst = os.path.join(t, "src.bin"), os.path.join(t, "dst.bin")
            open(src, "wb").write(os.urandom(50000))
            b6sh.push(os.ttyname(s), src, dst, 30)
            assert open(dst, "rb").read() == open(src, "rb").read(), "push content differs"
    finally:
        sh.kill()
        sh.wait()
        os.close(m)
        os.close(s)


def main():
    check(echo=False)
    check(echo=True)
    print("b6sh self-test OK")


if __name__ == "__main__":
    main()
