#!/usr/bin/env python3
"""Self-test for tools/ui_shots.py: the home screen and the power menu as PNGs of the panel size (status
bar text drawn, power menu different from home); unknown names refused. Skipped without the host build
of the apps (bash ui/build.sh host) or a host cc."""
import os
import shutil
import struct
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, ".."))
sys.path.insert(0, HERE)
import ui_shots  # noqa: E402
import test_ui as U  # noqa: E402


def main():
    if not shutil.which("cc") or not os.path.exists(os.path.join(U.BIN, "b6-launcher")):
        print("ui_shots self-test SKIPPED (no host cc or host build in %s)" % U.BIN)
        return
    with tempfile.TemporaryDirectory() as t:
        out = ui_shots.shots(t, ["home", "power"])
        assert [os.path.basename(p) for p in out] == ["home.png", "power.png"], out
        data = [open(p, "rb").read() for p in out]
        for d in data:
            assert d[:8] == b"\x89PNG\r\n\x1a\n" and struct.unpack(">II", d[16:24]) == (1072, 1448)
        assert data[0] != data[1], "power menu looks like home"
        r = subprocess.run([sys.executable, os.path.join(HERE, "..", "ui_shots.py"), t, "bogus"],
                           capture_output=True, text=True)
        assert r.returncode != 0 and "unknown screen" in r.stderr, r
    print("ui_shots self-test OK")


if __name__ == "__main__":
    main()
