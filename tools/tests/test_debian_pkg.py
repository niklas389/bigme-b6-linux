#!/usr/bin/env python3
"""Self-test for debian/pkg.sh (the B6's own Debian packages, built locally and by CI).
Static: the script takes nothing from dumps, device data or non-redistributable sources; every unit the image
used to enable is enabled by exactly one package. With built packages in work/debian/pkgs (newest version of
each): every overlay file is in exactly one package or image-only, no path is in two packages, conffiles are
the user-facing configuration only, no forbidden content (panel data, firmware, keys, fonts under EULA), the
versions agree, and the kernel package's boot image carries no panel data."""
import gzip
import io
import os
import re
import struct
import sys
import tarfile

REPO = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(REPO, "tools"))
import aptrepo  # noqa: E402

PKGS = os.path.join(REPO, "work", "debian", "pkgs")
NAMES = ["b6-release", "b6-base", "b6-einkd", "b6-ui", "b6-ui-fonts", "b6-koreader-port"]
NO_SCRIPT = ("b6-release", "b6-ui-fonts")      # nothing to do at the installation: no restart advised
FORBIDDEN = re.compile(r"waveform|dither2|g_c001|amazon|bookerly|authorized_keys|host_key|wpa_supplicant-wlan0|"
                       r"soc1_0_|WIFI_RAM_CODE|b6-cpufreq-volt|\.pem$|/mac$", re.I)


def rd(*p):
    return open(os.path.join(REPO, *p)).read()


def static():
    s = rd("debian", "pkg.sh")
    code = "\n".join(l for l in s.split("\n") if not l.lstrip().startswith("#"))
    for bad in ("dumps/", "work/super", "work/fonts", "work/ssh", "AUTH_KEYS", "work/device", "work/boot",
                "work/re", "hwparam", "eink_key"):
        assert bad not in code, bad
    units = {}
    for pkg in ("base", "einkd", "ui"):
        for u in re.search(r'UNITS_%s="([^"]*)"' % pkg, s).group(1).split():
            assert u not in units, u
            units[u] = pkg
    own = [u for u in units if not u.startswith("systemd-")]
    for u in own:
        assert os.path.exists(os.path.join(REPO, "debian", "overlay", "etc", "systemd", "system", u)), u
    assert units["einkd.service"] == "einkd" and units["b6-system.service"] == "ui" and units["b6-pm.service"] == "base"
    assert "b6-panel-data.service" in units and "b6-settings-helper.socket" in units
    # nothing is started or restarted by a package; units enabled at the first installation only
    post = s[s.index("postinst() {"):s.index("deb() {")]
    assert 'if [ "\\$1" = configure ] && [ -z "\\$2" ]; then' in post and "systemctl enable" in post
    assert "restart" not in post.replace("restarted", "") and "systemctl start" not in post
    k = s[s.index("b6-kernel.postinst"):]
    assert "/usr/local/sbin/b6-kernel install /usr/lib/b6/boot/b6-mainline.img" in k
    assert "/dev/disk/by-partlabel/boot_a" in k and "androidboot.slot_suffix=" in k     # not in an image build
    b = rd("debian", "build.sh")
    assert 'sh "$REPO/debian/pkg.sh" "$PKGDIR"' in b and "dpkg -i /var/cache/b6/pkgs/*.deb" in b
    assert "systemctl enable" not in b                      # the packages do it


def members(deb):
    m = aptrepo.ar_members(open(deb, "rb").read())
    data = tarfile.open(fileobj=io.BytesIO(m["data.tar.xz"]))
    ctl = tarfile.open(fileobj=io.BytesIO(m["control.tar.xz"]))
    conf = []
    if "./conffiles" in ctl.getnames():
        conf = ctl.extractfile("./conffiles").read().decode().split()
    return data, conf, ctl


def built():
    if not os.path.isdir(PKGS):
        return "no built packages"
    debs = {}
    for n in NAMES + ["b6-kernel"]:
        c = [f for f in os.listdir(PKGS) if f.startswith(n + "_")]
        if not c:
            if n == "b6-kernel":
                continue
            return "no built packages"
        debs[n] = os.path.join(PKGS, max(c, key=lambda f: os.path.getmtime(os.path.join(PKGS, f))))
    # a release holds unchanged packages with their older version (tools/pkgsame.py), never a newer one; b6-release
    # is always new
    vers = {n: aptrepo.field(aptrepo.fields(d), "Version") for n, d in debs.items()}
    v = vers["b6-release"]
    assert all(aptrepo.vercmp(x, v) <= 0 for x in vers.values()), vers
    for n, d in debs.items():                              # dependencies among them hold
        dep = aptrepo.field(aptrepo.fields(d), "Depends") or ""
        for m, op, want in re.findall(r"(b6-[a-z0-9-]+) \((>?=) ([^)]*)\)", dep):
            assert op == ">=" and aptrepo.vercmp(vers[m], want) >= 0, (n, m, op, want, vers[m])
    seen = {}
    for n in NAMES:
        data, conf, ctl = members(debs[n])
        for ti in data.getmembers():
            if ti.isdir():
                continue
            path = ti.name[2:]
            assert path not in seen, (path, n, seen.get(path))
            seen[path] = n
            assert not FORBIDDEN.search(path), (n, path)
            assert ti.uid == 0 and ti.gid == 0, path
        for c in conf:
            assert c[1:] in seen and c.startswith("/etc/"), c
            assert not c.startswith(("/etc/systemd/system/", "/etc/udev/", "/etc/polkit-1/")), c
        assert ("./postinst" in ctl.getnames()) == (n not in NO_SCRIPT), n
    for want in ("etc/b6-wifi.conf", "etc/b6-pm.conf", "etc/b6-power.conf", "etc/default/einkd"):
        n = seen[want]
        assert "/" + want in members(debs[n])[1], want
    # overlay: every file in a package, except the image-only ones
    ov = os.path.join(REPO, "debian", "overlay")
    image_only = set(re.search(r'IMAGE_ONLY="([^"]*)"', rd("debian", "pkg.sh")).group(1).split())
    for dp, _, fns in os.walk(ov):
        for f in fns:
            rel = os.path.relpath(os.path.join(dp, f), ov)
            assert (rel in seen) != (rel in image_only), rel
    for path, n in (("usr/local/bin/einkd", "b6-einkd"), ("usr/local/bin/b6-system", "b6-ui"),
                    ("usr/local/sbin/b6-suspend", "b6-base"), ("usr/local/sbin/b6-kernel", "b6-base"),
                    ("usr/local/sbin/b6-panel-data", "b6-base"), ("usr/local/bin/umtprd", "b6-base"),
                    ("usr/local/sbin/b6-koreader", "b6-koreader-port"),
                    ("usr/lib/aarch64-linux-gnu/qt6/plugins/platforms/libqeinkd.so", "b6-ui")):
        assert seen.get(path) == n, (path, seen.get(path))
    key = os.path.join(REPO, "debian", "b6-archive.asc")    # public half only; with it the APT source is packaged
    if os.path.exists(key):
        assert "PRIVATE KEY" not in open(key).read() and "BEGIN PGP PUBLIC KEY BLOCK" in open(key).read()
        base = members(debs["b6-base"])[0]
        assert base.extractfile("./usr/share/keyrings/b6-archive.asc").read() == open(key, "rb").read()
        src = base.extractfile("./etc/apt/sources.list.d/b6.sources").read().decode()
        assert "Signed-By: /usr/share/keyrings/b6-archive.asc\n" in src and "URIs: https://" in src
        assert "Suites: stable\n" in src and "Architectures: arm64\n" in src
    ui = aptrepo.fields(debs["b6-ui"])
    assert "b6-einkd (>= " in ui and "b6-ui-fonts (>= " in ui and "qml6-module-qtquick" in ui
    assert "b6-release, " in aptrepo.fields(debs["b6-base"]) and "Replaces: b6-ui\n" in aptrepo.fields(debs["b6-ui-fonts"]) + "\n"
    assert members(debs["b6-release"])[0].extractfile("./usr/share/b6/release").read().decode() == v + "\n"
    assert not any(p.startswith("usr/share/fonts/") and seen[p] == "b6-ui" and p.endswith(".ttf") for p in seen)
    how = "packages %s" % v
    if "b6-kernel" in debs:
        data, _, ctl = members(debs["b6-kernel"])
        img = data.extractfile("./usr/lib/b6/boot/b6-mainline.img").read()
        assert img[:8] == b"ANDROID!"
        ks, _, rs = struct.unpack_from("<3I", img, 8)
        ps = struct.unpack_from("<I", img, 36)[0]
        ro = ps + (ks + ps - 1) // ps * ps
        cpio = gzip.decompress(img[ro:ro + rs])
        names, o = [], 0                                   # newc entries: names and sizes
        while cpio[o:o + 6] == b"070701":
            f = [int(cpio[o + 6 + i * 8:o + 14 + i * 8], 16) for i in range(13)]
            names.append((cpio[o + 110:o + 110 + f[11] - 1].decode(), f[6]))
            o = (o + 110 + f[11] + 3) & ~3
            o = (o + f[6] + 3) & ~3
        assert len(names) > 10 and names[-1][0] == "TRAILER!!!", names[-3:]
        # no panel data files (programs may name the path); frames/: only the three the generator makes
        # without the waveform (timing template, plain drive squares)
        plain = {"frames", "frames/template.raw", "frames/du_black.raw", "frames/du_white.raw"}
        for n, size in names:
            assert n in plain or not re.search(r"firmware|waveform|dither|\.bin$|frames|du_seq|\.wbf", n), n
        assert b"postinst" in b"".join(n.encode() for n in ctl.getnames())
        how += ", kernel image without panel data"
    return how


def main():
    static()
    print("debian pkg self-test OK (%s)" % built())


if __name__ == "__main__":
    main()
