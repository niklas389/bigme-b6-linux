#!/usr/bin/env python3
"""Self-test for the Qt app track (docs/system-app.md, Q0): static checks of qt/sdk.sh, qt/build.sh and the CMake
skeleton (SDK built in the tool root, sources read-only, software scene graph, no animations in the QML); with an
amd64 SDK present (qt/sdk.sh amd64) it builds the tree and renders the hello app offscreen, checking the frame."""
import os
import re
import struct
import subprocess
import zlib

REPO = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
Q = os.path.join(REPO, "qt")


def rd(*p):
    with open(os.path.join(REPO, *p)) as f:
        return f.read()


def png_gray(path):
    """decode an 8-bit RGB/RGBA PNG (no interlace) -> (w, h, rows of gray values)"""
    d = open(path, "rb").read()
    assert d[:8] == b"\x89PNG\r\n\x1a\n"
    pos, idat, w = 8, b"", 0
    while pos < len(d):
        n, t = struct.unpack(">I4s", d[pos:pos + 8])
        body = d[pos + 8:pos + 8 + n]
        if t == b"IHDR":
            w, h, depth, ctype, _, _, inter = struct.unpack(">IIBBBBB", body)
            assert depth == 8 and ctype in (2, 6) and inter == 0, (depth, ctype, inter)
            bpp = 3 if ctype == 2 else 4
        elif t == b"IDAT":
            idat += body
        pos += 12 + n
    raw, stride, prev, rows = zlib.decompress(idat), w * bpp, bytearray(w * bpp), []
    for y in range(h):
        f, line = raw[y * (stride + 1)], bytearray(raw[y * (stride + 1) + 1:(y + 1) * (stride + 1)])
        for i in range(stride):
            a = line[i - bpp] if i >= bpp else 0
            b, c = prev[i], prev[i - bpp] if i >= bpp else 0
            if f == 1: line[i] = (line[i] + a) & 255
            elif f == 2: line[i] = (line[i] + b) & 255
            elif f == 3: line[i] = (line[i] + (a + b) // 2) & 255
            elif f == 4:
                p = a + b - c; pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                line[i] = (line[i] + (a if pa <= pb and pa <= pc else b if pb <= pc else c)) & 255
        rows.append([line[x * bpp] for x in range(w)])   # R channel: the test image is gray
        prev = line
    return w, h, rows


def static():
    assert "add_subdirectory(clockfont)" in rd("qt", "CMakeLists.txt") and "b6-clockfont" in rd("debian", "build.sh")
    unit = rd("debian", "overlay", "etc", "systemd", "system", "b6-clockfont.service")
    assert "QT_QPA_PLATFORM=offscreen" in unit and "/run/b6-clock.pgm" in unit and "EnvironmentFile=-/etc/default/einkd" in unit
    assert '"/run/b6-clock.pgm"' in rd("einkd", "einkd.c")
    sdk, build = rd("qt", "sdk.sh"), rd("qt", "build.sh")
    assert "debian_toolroot.py\" run \"$TR\" mmdebstrap" in sdk          # no host apt/dpkg
    for p in ("qt6-base-private-dev", "qt6-declarative-dev", "qt6-l10n-tools", "qml6-module-qtquick"):
        assert p in sdk, p
    assert "arm64|amd64)" in sdk and "--print-runtime" in sdk
    assert "-S /repo/qt" in build and "/work/qt/build-$ARCH" in build    # sources read-only, output in work/
    tr = rd("tools", "debian_toolroot.py")
    assert 'mount -o remount,bind,ro "$R/repo"' in tr
    top = rd("qt", "CMakeLists.txt")
    assert "find_package(Qt6 6.8 REQUIRED" in top and "-Werror" in top
    main = rd("qt", "hello", "main.cpp")
    assert "setGraphicsApi(QSGRendererInterface::Software)" in main     # no GPU driver on mainline
    for root, _, files in os.walk(Q):
        for f in files:
            if f.endswith(".qml"):
                s = rd(os.path.relpath(os.path.join(root, f), REPO))
                assert not re.search(r"\b(Behavior|NumberAnimation|PropertyAnimation|Transition)\b", s), f  # e-ink
    out = subprocess.run([os.path.join(Q, "sdk.sh"), "arm64", "--print-runtime"], capture_output=True, text=True)
    assert out.returncode == 0 and "qml6-module-qtquick-window" in out.stdout, out


def live():
    sdk = os.path.join(REPO, "work", "qt", "sdk-amd64")
    if not os.path.exists(os.path.join(sdk, "usr", "bin", "cmake")):
        print("  (no work/qt/sdk-amd64: build and render skipped)")
        return
    r = subprocess.run([os.path.join(Q, "build.sh"), "amd64"], capture_output=True, text=True)
    assert r.returncode == 0, r.stdout[-2000:] + r.stderr[-2000:]
    png = os.path.join(REPO, "work", "qt", "test-hello.png")
    if os.path.exists(png):
        os.unlink(png)
    r = subprocess.run(["python3", os.path.join(REPO, "tools", "debian_toolroot.py"), "run", sdk, "env",
                        "QT_QPA_PLATFORM=offscreen", "LANG=C.UTF-8", "/work/qt/build-amd64/hello/b6-qt-hello",
                        "--grab", "/work/qt/test-hello.png"], capture_output=True, text=True, timeout=120)
    assert r.returncode == 0 and "1072x1448 ok" in r.stdout, r.stdout + r.stderr
    w, h, rows = png_gray(png)
    assert (w, h) == (1072, 1448)
    assert all(v < 32 for v in rows[10][::50]) and all(v < 32 for v in rows[63][::50])  # bar black, 64 px high
    assert all(v > 223 for v in rows[64][::50]) and all(v > 223 for v in rows[300][::50])
    mid = rows[724]
    dark = [x for x, v in enumerate(mid) if v < 128]
    assert dark and 300 < min(dark) and max(dark) < 772, (min(dark), max(dark))         # centred text
    # b6-clockfont: the sleep-screen clock's digits for einkd, a PGM of 11 cells with ink in every one
    pgm = os.path.join(REPO, "work", "qt", "test-clock.pgm")
    if os.path.exists(pgm):
        os.unlink(pgm)
    r = subprocess.run(["python3", os.path.join(REPO, "tools", "debian_toolroot.py"), "run", sdk, "env",
                        "QT_QPA_PLATFORM=offscreen", "LANG=C.UTF-8", "B6_CLOCK_HEIGHT=120",
                        "/work/qt/build-amd64/clockfont/b6-clockfont", "/work/qt/test-clock.pgm"],
                       capture_output=True, text=True, timeout=120)
    assert r.returncode == 0 and "weight 600" in r.stdout, r.stdout + r.stderr
    head, w, h, mx, data = open(pgm, "rb").read().split(None, 4)
    w, h = int(w), int(h)
    assert head == b"P5" and mx == b"255" and w % 11 == 0 and 118 <= h <= 130 and len(data) == w * h, (w, h, len(data))
    cw = w // 11
    for g in range(11):
        ink = sum(data[y * w + g * cw + x] > 128 for y in range(h) for x in range(cw))
        assert (300 if g == 10 else 1200) < ink < cw * h * 0.7, (g, ink)
    assert all(data[y * w + 10 * cw + x] < 64 for y in range(h) for x in (0, cw - 1))     # the colon: centred
    print("  amd64 build + offscreen render, clock digits ok")


static()
live()
print("qt build self-test OK")
