#!/usr/bin/env python3
"""Self-test for debian/build.sh, debian/install.sh and debian/overlay (docs/debian.md D1): units reference
existing programs and are enabled; secrets never enter the tarball (no private host keys, WiFi networks, MAC,
per-chip voltages; only the public authorized_keys); root locked; install keeps numeric owners and copies the
device-local files on the device (wpa config 0600); the rc-service shim maps to systemctl."""
import os
import re
import subprocess
import tempfile

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")
DEB = os.path.join(ROOT, "debian")
OVL = os.path.join(DEB, "overlay")


def units():
    d = os.path.join(OVL, "etc/systemd/system")
    return {f: open(os.path.join(d, f)).read() for f in os.listdir(d) if f.endswith(".service")}


def main():
    image = open(os.path.join(DEB, "build.sh")).read()
    build = image + open(os.path.join(DEB, "pkg.sh")).read()     # the stage is built as packages (debian/pkg.sh)
    # the picture of einkd's own sleep screen is generated into the image; the option is documented
    assert 'tools/b6_sleep_image.py" -o "$E_/usr/share/b6/sleep.pam"' in build
    assert "#EINKD_SLEEP_SCREEN=dim" in open(os.path.join(DEB, "overlay", "etc", "default", "einkd")).read()
    inst = open(os.path.join(DEB, "install.sh")).read()
    # Qt (docs/system-app.md): runtime packages from qt/sdk.sh, plugin into Debian's Qt plugin dir, owned by root
    assert '$("$REPO/qt/sdk.sh" arm64 --print-runtime)' in build
    assert "usr/lib/aarch64-linux-gnu/qt6/plugins/platforms/libqeinkd.so" in build
    assert build.count("libqeinkd.so") >= 2      # staged from the Qt build into its plugin directory
    assert "b6-qt-einktest" not in build and "b6-qt-hello" not in build
    # Q2: the Qt status bar replaces the LVGL one; as user b6; icon font with its license
    assert "b6-system.service" in build and "b6-statusbar" not in build
    sysu = open(os.path.join(OVL, "etc/systemd/system/b6-system.service")).read()
    assert "User=b6" in sysu and "QT_QPA_PLATFORM=einkd" in sysu and "BindsTo=einkd.service" in sysu
    assert "MaterialSymbolsRounded.ttf" in build and "LICENSE.material-symbols" in build
    # Q3: the Qt overlay replaces the LVGL one; root actions only through the polkit rule (exact units and verbs)
    assert "b6-overlay" not in build and " polkitd " in build and "etc/polkit-1/*" in build
    rules = open(os.path.join(OVL, "etc/polkit-1/rules.d/50-b6.rules")).read()
    assert 'subject.isInGroup("b6")' in rules and rules.count("polkit.Result.YES") == 8
    assert "b6-power@(shutdown|empty|reboot|fastboot)" in rules and "slot" not in rules
    assert "org.freedesktop.timedate1.set-timezone" in rules and "org.freedesktop.locale1.set-locale" in rules
    # Settings: Qt app as user b6, root side = socket-activated helper (group b6 only)
    sock = open(os.path.join(OVL, "etc/systemd/system/b6-settings-helper.socket")).read()
    assert "SocketGroup=b6" in sock and "SocketMode=0660" in sock and "Accept=yes" in sock
    assert "b6-settings-helper.socket" in re.search(r'UNITS_ui="([^"]+)"', build, re.S).group(1).split()
    assert "User=b6" in units()["b6-settings.service"] and "/usr/local/libexec/b6-settings-helper" in build
    pw = open(os.path.join(OVL, "etc/systemd/system/b6-power@.service")).read()
    assert "ExecStart=/usr/local/sbin/b6-power %i" in pw and "[Install]" not in pw
    usb = open(os.path.join(OVL, "usr/local/sbin/b6-usb")).read()
    # journal: kernel warnings and errors only, once the boot is good; no line per wake from resolved
    ok = units()["b6-boot-ok.service"]
    assert ok.index("b6slot mark") < ok.index("echo 5 > /sys/module/printk/parameters/devkmsg_level")
    assert "LogLevelMax=notice" in open(os.path.join(OVL, "etc/systemd/system/systemd-resolved.service.d/b6.conf")).read()
    # battery history: no sample before the saved state of charge is restored
    assert "After=b6-gauge.service" in units()["b6-battlog.service"]
    assert 'OFF=${B6_USB_OFF:-/var/lib/b6/usb-off}' in usb and '[ -e "$OFF" ] || bind' in usb
    for s in ("build.sh", "install.sh"):
        subprocess.run(["sh", "-n", os.path.join(DEB, s)], check=True)
        assert os.access(os.path.join(DEB, s), os.X_OK), s
    assert "set -eu" in build and "set -eu" in inst

    # units: every ExecStart program exists (overlay, shared rootfs scripts, or a Debian package path), enabled
    shared = {"b6-pm", "b6-wifi", "b6-suspend", "b6-battlog", "b6-gauge", "b6-serial", "b6-power-key", "b6-power", "b6-koreader", "b6-panel-data", "b6-sdcard", "b6-bluetooth", "b6-factory-reset"}
    m = re.search(r"for f in ([\w\- ]+); do\n\tinstall -m 0755 \"\$REPO/rootfs/overlay/usr/local/sbin/\$f\"", build)
    assert 'rootfs/overlay/usr/local/sbin/b6-koreader" "$K/usr/local/sbin/b6-koreader"' in build   # its own package
    assert m and set(m.group(1).split()) | {"b6-koreader"} == shared, m and m.group(1)
    helpers = set(re.search(r"for p in ([\w ]+); do\n\t\"\$CC\" -static", build).group(1).split())
    enabled = " ".join(re.findall(r'UNITS_[a-z]+="([^"]*)"', build, re.S)).split()     # per package
    for name, text in units().items():
        # on demand, not at boot: koreader (launcher, rc-service shim), b6-power@ (power menu through polkit),
        # b6-settings (launcher), b6-settings-helper@ (per connection of its socket), b6-gauge-save (b6-gauge.timer), b6-sdcard@ (udev), b6-bluetooth (switched on by hand), einkterm (Terminal app, or the launcher failed)
        assert (name in enabled) != (name in ("koreader.service", "b6-power@.service", "b6-settings.service", "b6-settings-helper@.service", "b6-gauge-save.service", "b6-sdcard@.service", "b6-bluetooth.service", "einkterm.service", "b6-factory-reset.service")), "%s enabled state" % name
        for cmd in re.findall(r"^Exec(?:Start|Stop|StartPre|StartPost)=(\S+)", text, re.M):
            if cmd.startswith("/usr/local/sbin/"):
                assert cmd.rsplit("/", 1)[1] in shared or os.path.exists(os.path.join(OVL, cmd[1:])), cmd
            elif cmd.startswith("/usr/local/bin/"):
                ui = {"einkd", "einkctl", "einkterm", "b6-system", "b6-launcher", "b6-settings", "b6-clockfont"}
                assert cmd.rsplit("/", 1)[1] in helpers | ui | {"reboot-bootloader", "umtprd"}, cmd
            elif cmd == "/usr/local/libexec/b6-settings-helper":
                assert "/usr/local/libexec/b6-settings-helper" in build
            elif cmd.startswith("/usr/local/lib/"):
                assert os.access(os.path.join(OVL, cmd[1:]), os.X_OK), cmd
            else:
                assert cmd in ("/bin/sh", "/bin/touch", "/bin/rm", "/bin/sleep", "/bin/sync"), cmd
        if name not in ("koreader.service", "b6-power@.service", "b6-settings.service", "b6-settings-helper@.service", "b6-gauge-save.service", "b6-sdcard@.service", "b6-bluetooth.service", "einkterm.service"):
            assert "[Install]" in text and "WantedBy=multi-user.target" in text, name
    # the home screen does not wait for basic.target (udev's partition events, 2 s): these start early
    for u in ("b6-panel-data", "einkd", "b6-launcher", "b6-system", "b6-pm"):
        t = units()[u + ".service"]
        assert "DefaultDependencies=no" in t and "Conflicts=shutdown.target" in t and "Before=shutdown.target" in t, u
        assert not re.search(r"^After=.*einkd\.service", t, re.M), u    # the Qt plugin waits for its socket
        assert not re.search(r"^(After|Requires|Wants)=.*(udev|basic\.target|local-fs\.target|einkterm)", t, re.M), u
    for u in ("systemd-networkd.service", "systemd-resolved.service", "systemd-timesyncd.service"):
        assert u in enabled
    assert "systemd-networkd-wait-online.service" in re.search(r'MASK_base="([^"]+)"', build).group(1)
    drop = open(os.path.join(OVL, "etc/systemd/system/wpa_supplicant@wlan0.service.d/b6.conf")).read()
    assert "PartOf=b6-wifi.service" in drop and "Wants=wpa_supplicant@wlan0.service" in units()["b6-wifi.service"]
    assert open(os.path.join(OVL, "etc/b6-mainline")).read().strip()
    # umtprd from the APKBUILD's commit, hash-checked before unpacking, with our FunctionFS patch
    assert build.index("sha512sum -c") < build.index('tar -xzf "$U/src.tar.gz"') < build.index("patch -d \"$U/uMTP-Responder-$UC\" -p1")
    for p in ("reopen-endpoints.patch", "endpoint-shutdown.patch"):     # same patches as the APKBUILD
        assert '-p1 -s < "$REPO/rootfs/umtp/%s"' % p in build, p
    # watchdog: pinger found by its process name (pidof matches argv[0] = /init), property set over D-Bus
    wh = open(os.path.join(OVL, "usr/local/lib/b6/watchdog-handover")).read()
    assert "pgrep -x b6wdping" in wh and "pidof" not in "\n".join(l for l in wh.splitlines() if not l.startswith("#"))
    assert wh.index("kill") < wh.index("ioctl($f, 0xC0045708, $v)") < wh.index("RuntimeWatchdogUSec t")
    assert 'echo 0 > "$W/pretimeout"' not in wh                    # sysfs pretimeout is read-only
    assert "T=${B6_WDT_USEC:-16000000}" in wh          # deadline 16 s, systemd pings every 8 s
    assert "b6-watchdog.service" in build
    # CONNSYS firmware: package from the vendor data (version = vendor build), installed by dpkg in the build;
    # install.sh copies the device's files only when the package is missing
    fw = open(os.path.join(ROOT, "debian", "firmware-deb.sh")).read()
    assert "ro\\.vendor\\.build\\.version\\.incremental" in fw and "dpkg-deb --root-owner-group" in fw
    assert 'case $OUT in "$REPO"/work/*)' in fw                      # stays in work/ (never committed)
    assert "chroot \\\"\\$1\\\" sh -c 'dpkg -i /var/cache/b6/pkgs/*.deb'" in image and "systemctl enable" not in image
    assert "if [ ! -e $T/usr/share/doc/b6-connsys-firmware/copyright ]; then" in inst
    # D3: KOReader as user b6 with its overlay in /run/b6 (b6 cannot write /run), group-writable shared state
    ko = units()["koreader.service"]
    assert "User=b6" in ko and "B6_KO_OVERLAY=/run/b6/" in ko and "HOME=/home/b6" in ko
    tf = open(os.path.join(OVL, "etc/tmpfiles.d/b6.conf")).read()
    for line in ("d /run/b6 2775 root b6", "f /run/b6light 0664 root b6", "d /var/lib/b6 2775 root b6",
                 "d /var/lib/b6light 2775 root b6"):
        assert line in tf, line
    um = open(os.path.join(OVL, "etc/umtprd/umtprd.conf")).read()
    assert re.findall(r'^storage "(\S+)" "[^"]+" "rw,uid=1000,gid=1000"', um, re.M) == \
        ["/home/b6/Books", "/home/b6/.config/koreader"]
    assert "B6_UID=1000" in build and "useradd -m -u $B6_UID" in build and "LANG=en_US.UTF-8" in build
    assert build.index("useradd") < build.index("dpkg -i")
    kd = open(os.path.join(ROOT, "debian", "koreader-deb.sh")).read()
    assert "KO_SHA256=" in kd and "armv80_check.py" in kd and 'out.insert(i + 1, "Depends: libc6 (>= 2.34)")' in kd
    # logind leaves the power key and the cover to b6keys / b6-suspend
    ld = open(os.path.join(OVL, "etc/systemd/logind.conf.d/b6.conf")).read()
    assert "HandlePowerKey=ignore" in ld and "HandleLidSwitch=ignore" in ld
    assert "-s" in open(os.path.join(OVL, "etc/default/dropbear")).read()       # key login only

    # UI font: sans-serif prefers Amazon Ember (local copy from work/ only), then Noto Sans
    fc = open(os.path.join(OVL, "etc/fonts/conf.d/60-b6-ui.conf")).read()
    assert re.search(r"<family>sans-serif</family>\s*<prefer>\s*<family>Amazon Ember</family>\s*"
                     r"<family>Noto Sans</family>", fc), fc
    assert 'readonly property string font: "sans-serif"' in open(os.path.join(ROOT, "qt/common/Style.qml")).read()
    assert 'EMBER=${EMBER:-$REPO/work/fonts/amazon-ember}' in build
    assert 'BOOKERLY=${BOOKERLY:-$REPO/work/fonts/bookerly}' in build and '["cre_font"] = "Bookerly"' in build
    assert build.index("koreader-settings.seed\\\" \\\"\\$1/home/b6/.config/koreader/settings.reader.lua") > build.index("useradd")
    kol = open(os.path.join(ROOT, "rootfs/overlay/usr/local/sbin/b6-koreader")).read()
    assert "export EXT_FONT_DIR=${EXT_FONT_DIR:-/usr/local/share/fonts}" in kol

    # secrets: nothing device-local in the overlay or the build; private host keys removed; root locked;
    # no non-redistributable fonts tracked
    for dp, _, fs in os.walk(OVL):
        for f in fs:
            assert not re.search(r"host_key|wpa_supplicant.*\.conf$|^mac$|cpufreq-volt|\.pem$|id_", f), f
    tracked = subprocess.run(["git", "-C", ROOT, "ls-files"], capture_output=True, text=True).stdout
    assert not re.search(r"(?i)amazon.?ember|bookerly", tracked), "Amazon fonts must stay out of git"
    assert 'rm -f \\"\\$1\\"/etc/dropbear/dropbear_*_host_key*' in build
    assert 'passwd -l root' in build
    # the kernel carries only the upstream regulatory.db keys: Debian's default alternative (own signature) is
    # rejected and the country stays 00 (found 2026-12-18)
    assert 'update-alternatives --set regulatory.db /lib/firmware/regulatory.db-upstream' in build
    assert 'wireless-regdb' in build
    assert re.search(r"AUTH_KEYS=\$\{AUTH_KEYS:-\$REPO/work/ssh/authorized_keys\}", build)
    assert "b6_claude\"" not in build and "wpa_supplicant.conf" not in build

    # install (one root, 2026-12-13): main = "linux", rescue = "super"; --erase required; never the running or a
    # mounted partition; numeric owners; only device-local files copied on the device (wpa 0600); no user data
    assert 'main) PART=linux; LABEL=b6root ;; rescue) PART=super; LABEL=b6rescue ;;' in inst
    assert '[ "${2:-}" = --erase ] ||' in inst
    assert re.search(r"^PKGS=.*\be2fsprogs\b", build, re.S | re.M)     # mkfs.ext4 for install.sh on the device
    remote = inst[inst.index("D=/dev/disk/by-partlabel/"):]
    assert remote.index("is the running root") < remote.index("is mounted") < remote.index("mkfs.ext4")
    assert "tar --numeric-owner -xpf - -C $T" in inst
    for f in ("dropbear_*_host_key*", "wpa_supplicant-wlan0.conf", "var/lib/b6-wifi/mac", "etc/b6-cpufreq-volt",
              "etc/b6-power.conf", "etc/b6-wifi.conf", "etc/b6-pm.conf"):
        assert f in remote, f
    assert "umask 077" in remote and "chmod 0600 $W" in remote
    assert "home/b6" not in remote and "var/lib/b6 " not in remote          # fresh start: no user data
    # the rescue system is an image of its own (--rescue): no KOReader, no b6-kernel (its postinst writes a slot); the
    # installer takes no other image for it, and the update leaves an older full copy alone
    assert "RESCUE_TAR=${RESCUE_TAR:-$REPO/work/debian/b6-rescue.tar}" in inst and "= minimal ] || {" in inst
    assert inst.index("is no rescue system") < inst.index("mkfs.ext4 -q -F -L '$LABEL'") and '< "$SRC"' in inst
    main_only = image[image.index("if [ $KIND = main ]; then\ncp"):]
    main_only = main_only[:main_only.index("\nfi\n")]
    assert "b6-koreader-port_*.deb" in main_only and "b6-kernel_*.deb" in main_only
    assert "PARTLABEL=super" in image and 'echo b6-rescue > "$STAGE/etc/hostname"' in image and "'minimal\\n" in image
    ru = units()["b6-rescue-ui.service"]
    assert "ConditionPathExists=/etc/b6-rescue" in ru and "ConditionPathExists=!/b6factory/request" in ru
    assert "ConditionPathExists=!/etc/b6-rescue" in units()["b6-launcher.service"] and "User=b6" in ru
    code = "\n".join(l for l in inst.splitlines() if not l.lstrip().startswith("#"))
    assert "set-active" not in code and "reboot" not in code
    assert open(os.path.join(OVL, "etc/fstab")).read().splitlines()[-1].split() == ["PARTLABEL=linux", "/", "ext4",
                                                                                   "rw,noatime", "0", "1"]
    # good boot: slot marked + init counter cleared after the UI; b6slot built; b6-kernel trial on the other slot
    ok = units()["b6-boot-ok.service"]
    assert "ExecStart=/usr/local/bin/b6slot mark" in ok and "ExecStart=/bin/rm -f /b6boot.count" in ok
    assert "b6slot" in helpers and "b6-boot-ok.service" in enabled
    # not good without a display: run the unit's own check on the engine's state line
    chk = re.search(r"^ExecStartPre=/bin/sh -c '(.*)'$", ok, re.M).group(1).replace("$$", "$")
    assert ok.index("/bin/sleep 30") < ok.index("b6eink/state") < ok.index("ExecStart=/usr/local/bin/b6slot mark")
    with tempfile.TemporaryDirectory() as td:
        st = os.path.join(td, "state")
        chk = chk.replace("/sys/kernel/debug/b6eink/state", st)
        assert subprocess.run(["sh", "-c", chk]).returncode == 0            # a kernel without the engine
        for text, good in (("seq 0 busy 0 pending 1 known 0\n", False), ("seq 7 busy 0 pending 0 known 1\n", True),
                           ("seq 120 busy 1 pending 0\nscanout paused\n", True)):
            open(st, "w").write(text)
            assert (subprocess.run(["sh", "-c", chk]).returncode == 0) == good, text
    bk = open(os.path.join(OVL, "usr/local/sbin/b6-kernel")).read()
    ins = bk[bk.index("install)"):bk.index("both)")]
    assert ins.index("prearm") < ins.index('write "$2" "$other"') < ins.index('set-active -t 3 "$other"')
    assert "drop_caches" in bk and "read-back differs" in bk and "ANDROID!" in bk and "seccfg" in bk
    assert not re.search(r"^[^#]*\breboot\b", bk, re.M)                      # never reboots itself
    # rc-service shim
    with tempfile.TemporaryDirectory() as t:
        sc = os.path.join(t, "systemctl")
        open(sc, "w").write('#!/bin/sh\necho "$*" >> %s/calls\n[ "$1" = -q ] && [ "$3" = b6-wifi.service ]\n' % t)
        os.chmod(sc, 0o755)
        env = dict(os.environ, PATH=t + ":" + os.environ["PATH"])
        shim = os.path.join(OVL, "usr/local/sbin/rc-service")
        r = [subprocess.run(["sh", shim, *a], env=env).returncode
             for a in (("b6-wifi", "stop"), ("b6-wifi", "status"), ("b6-usb", "status"), ("x", "bogus"))]
        assert r == [1, 0, 1, 2], r     # stop: fake systemctl returns 1 for non -q calls
        assert open(os.path.join(t, "calls")).read().splitlines() == [
            "stop b6-wifi.service", "-q is-active b6-wifi.service", "-q is-active b6-usb.service"]
print("debian build self-test OK")


if __name__ == "__main__":
    main()
