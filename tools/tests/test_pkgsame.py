#!/usr/bin/env python3
"""Self-test for tools/pkgsame.py and tools/src_epoch.sh: made-up packages; which differences count and which do not,
the newest published version is the one compared with, a boot image without its AVB data."""
import os
import struct
import subprocess
import sys
import tempfile

REPO = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
TOOLS = os.path.join(REPO, "tools")


def boot_image(body, salt):
    img = b"ANDROID!" + body
    foot = b"AVBf" + struct.pack(">LLQQQ", 1, 0, len(img), len(img) + len(salt), 64)
    return img + salt + foot.ljust(64, b"\0")


def main():
    with tempfile.TemporaryDirectory() as t:
        def make(where, version, files, depends="b6-base (>= 1.0), libc6 (>= 2.4)", name="b6-x", script="exit 0\n",
                 epoch="100", modes=None, extra=()):
            root = tempfile.mkdtemp(dir=t)
            for p, data in files.items():
                f = os.path.join(root, p)
                os.makedirs(os.path.dirname(f), exist_ok=True)
                with open(f, "wb") as h:
                    h.write(data)
                os.chmod(f, (modes or {}).get(p, 0o644))
            sc = os.path.join(t, "postinst")
            with open(sc, "w") as h:
                h.write("#!/bin/sh\n" + script)
            os.makedirs(os.path.join(t, where), exist_ok=True)
            out = os.path.join(t, where, "%s_%s_arm64.deb" % (name, version))
            subprocess.run([sys.executable, os.path.join(TOOLS, "mkdeb.py"), root, "-o", out, "--name", name,
                            "--version", version, "--arch", "arm64", "--depends", depends, "--description", "test",
                            "--script", "postinst=" + sc, *extra], check=True, env=dict(os.environ, SOURCE_DATE_EPOCH=epoch))
            return out

        def same(new, prev="prev"):
            r = subprocess.run([sys.executable, os.path.join(TOOLS, "pkgsame.py"), new, os.path.join(t, prev)],
                               capture_output=True, text=True)
            assert r.returncode in (0, 1) and bool(r.stdout) == (r.returncode == 0), r
            return r.stdout.strip() or None, r.stderr

        files = {"usr/bin/a": b"program", "etc/x.conf": b"k=1\n", "boot.img": boot_image(b"kernel" * 50, b"salt-one")}
        make("prev/pool", "1.9.0", dict(files, **{"usr/bin/a": b"older"}))
        old = make("prev/pool", "1.10.0", files)                    # higher than 1.9.0 as a Debian version
        make("prev/pool", "3.0", files, name="b6-x-fonts")          # a name that only starts the same
        # version, versions of our own packages, file times, AVB data: do not count
        again = dict(files, **{"boot.img": boot_image(b"kernel" * 50, b"another!")})
        assert same(make("new", "2.0", again, depends="b6-base (>= 1.7), libc6 (>= 2.4)", epoch="9999"))[0] == old
        # everything else does
        for what, kw in (("usr/bin/a", dict(files=dict(files, **{"usr/bin/a": b"Program"}))),
                         ("usr/bin/a", dict(files=files, modes={"usr/bin/a": 0o755})),
                         ("boot.img", dict(files=dict(files, **{"boot.img": boot_image(b"Kernel" * 50, b"salt-one")}))),
                         ("usr/bin/b", dict(files=dict(files, **{"usr/bin/b": b""}))),
                         ("etc/x.conf", dict(files={k: v for k, v in files.items() if k != "etc/x.conf"})),
                         ("postinst", dict(files=files, script="exit 1\n")),
                         ("conffiles", dict(files=files, extra=["--conffile", "/etc/x.conf"])),
                         ("control fields", dict(files=files, extra=["--field", "Replaces: b6-y"])),
                         ("control fields", dict(files=files, depends="b6-base (>= 1.0), libc6 (>= 2.5)")),
                         ("control fields", dict(files=files, depends="b6-base (= 1.0), libc6 (>= 2.4)")),
                         ("control fields", dict(files=files, depends="libc6 (>= 2.4)"))):
            got, err = same(make("new", "2.0", **kw))
            assert got is None and what in err, (what, got, err)
        got, err = same(make("new", "2.0", files, name="b6-new"))
        assert got is None and "not published yet" in err, err

    def epoch(*paths):
        return subprocess.run([os.path.join(TOOLS, "src_epoch.sh"), *paths], capture_output=True, text=True,
                              check=True).stdout.strip()
    assert epoch("no/such/path") == "1767225600" and epoch("mainline", "initramfs").isdigit()
    print("pkgsame self-test OK")


if __name__ == "__main__":
    main()
