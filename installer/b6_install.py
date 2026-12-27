#!/usr/bin/env python3
"""Installer for the Bigme B6 (docs/installer.md), steps 1 to 4: tools, backup, backup check, compatibility report.
Linux only. This version ONLY READS from the reader; installing does not exist yet.

  b6_install.py check                 are the tools, the USB permission and the disk space there?
  b6_install.py backup DIR            read everything except userdata into DIR (about 15 minutes); run it again with the
                                      same DIR to go on after an interruption
  b6_install.py verify DIR            is the backup complete, readable and unchanged?
  b6_install.py report DIR [-o FILE]  can our system run on this reader? No serial number, address or key in it

The backup holds the reader's identity (serial number, WiFi address, keys): keep it private, never upload it.
Reading is done by mtkclient (`mtk`), which the user installs. Its messages and exit status are not relied on (it ends
with 0 after failed reads too): only sizes, contents and a second reading count.
Exit status: 0 ok, 1 not ok, 2 usage.
"""
import argparse
import glob
import json
import os
import shutil
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import b6compat as C  # noqa: E402

FREE_MIB = 14 * 1024                # the backup itself: 12.9 GB, plus the second reading
TWICE_MAX = 128 << 20               # partitions up to this size are read twice
MTK = os.environ.get("B6_MTK", "mtk")
UDEV = 'SUBSYSTEM=="usb", ATTRS{idVendor}=="0e8d", TAG+="uaccess"\n' \
       'SUBSYSTEM=="tty", ATTRS{idVendor}=="0e8d", TAG+="uaccess"'
UDEV_DIRS = os.environ.get("B6_UDEV", "/etc/udev/rules.d:/usr/lib/udev/rules.d:/run/udev/rules.d").split(":")
SUMS = "SHA256SUMS"


def say(level, text):
    print("  %-5s %s" % (level, text), flush=True)


def show(results):
    for level, text in results:
        say(level, text)
    return not any(level == C.STOP for level, _ in results)


def free_mib(d):
    while not os.path.isdir(d):
        d = os.path.dirname(os.path.abspath(d))
    return shutil.disk_usage(d).free >> 20


def check(d="."):
    out = []
    for tool, pkg in ((MTK, "mtkclient"), ("debugfs", "e2fsprogs"), ("fastboot", "android-tools")):
        out.append((C.OK, tool + " found") if shutil.which(tool) else
                   (C.STOP if tool != "fastboot" else C.NOTE, "%s is missing: install %s" % (tool, pkg)))
    rules = ""
    for r in UDEV_DIRS:
        for f in glob.glob(os.path.join(glob.escape(r), "*.rules")):
            try:
                rules += open(f, errors="replace").read()
            except OSError:
                pass
    if any("0e8d" in x.lower() and ("uaccess" in x or "MODE" in x) for x in rules.splitlines()):
        out.append((C.OK, "USB permission for the reader is set up"))
    else:
        out.append((C.NOTE, "no USB permission rule for the reader. As root, write these two lines to "
                            "/etc/udev/rules.d/70-bigme-b6.rules, then run 'udevadm control --reload':\n" + UDEV))
    if shutil.which("systemctl") and subprocess.run(["systemctl", "is-active", "-q", "ModemManager"],
                                                    stdin=subprocess.DEVNULL, capture_output=True).returncode == 0:
        out.append((C.NOTE, "ModemManager is running and may disturb the connection: stop it for the backup"))
    mib = free_mib(d)
    out.append((C.OK if mib >= FREE_MIB else C.STOP, "%d GiB free (needed: %d)" % (mib >> 10, FREE_MIB >> 10)))
    return show(out)


def mtk(d, *args):
    """One mtkclient call in d. Its session file .state lies there: calls after the first need no reconnect."""
    try:
        subprocess.run([MTK, *args], cwd=d, stdin=subprocess.DEVNULL, check=False)
    except OSError as e:
        raise C.BackupError("cannot run %s: %s" % (MTK, e))


def drop_state(d):
    if os.path.exists(os.path.join(d, ".state")):
        os.remove(os.path.join(d, ".state"))


def backup(d):
    if not os.path.isdir(d):
        os.makedirs(d, mode=0o700)
    elif os.listdir(d) and not os.path.exists(C.path(d, "boot1")):
        raise C.BackupError("%s is not empty and holds no backup" % d)
    if os.path.exists(os.path.join(d, SUMS)):
        print("This backup is complete already. Checking it.")
        return verify(d)
    left = FREE_MIB - (sum(os.path.getsize(f) for f in glob.glob(os.path.join(glob.escape(d), "*.bin"))) >> 20)
    if free_mib(d) < left:
        raise C.BackupError("not enough disk space: %d GiB more needed" % ((left - free_mib(d) >> 10) + 1))
    drop_state(d)                   # of an earlier session: mtkclient would crash on it after a restart of the reader
    print("Reading only; nothing on the reader is changed.\n"
          "Battery at 60 % or more. Switch the reader off completely, then connect the USB cable. No key is needed.\n"
          "If nothing happens within a minute: hold the power key for 10 seconds.", flush=True)
    mtk(d, "rf", "--parttype", "boot1", "boot1.new")
    b = os.path.join(d, "boot1.new")
    if not os.path.exists(b) or open(b, "rb").read(9) != b"EMMC_BOOT":
        raise C.BackupError("no connection to the reader. Hold its power key for 10 seconds and try again")
    if os.path.exists(C.path(d, "boot1")) and open(b, "rb").read() != C.whole(d, "boot1"):
        raise C.BackupError("%s holds the backup of another reader" % d)
    os.replace(b, C.path(d, "boot1"))
    mtk(d, "rf", "--parttype", "boot2", "boot2.bin")
    mtk(d, "rs", "0", "34", "gpt_new.bin")
    # an interrupted backup goes on only with the same reader in the same state
    if os.path.exists(C.path(d, "gpt_primary")) and C.whole(d, "gpt_primary") != C.whole(d, "gpt_new"):
        raise C.BackupError("%s holds the backup of another reader or of another state of this one" % d)
    os.replace(C.path(d, "gpt_new"), C.path(d, "gpt_primary"))
    h, parts = C.table(d)
    mtk(d, "rs", str(h["alt"] - 32), "33", "gpt_secondary.bin")
    size = C.sizes(parts)
    for attempt in range(2):
        todo = [n for n in C.missing(d, parts) if n in size]
        if not todo:
            break
        print("\nReading %d partitions, %.1f GB ..." % (len(todo), sum(size[n] for n in todo) / 1e9), flush=True)
        mtk(d, "rl", "--skip", ",".join(n for n in size if n not in todo), ".")
    bad = C.missing(d, parts)
    if bad:
        raise C.BackupError("not read completely: %s. Run the same command again" % ", ".join(bad))

    small = [n for n in size if n not in C.NOT_READ and size[n] <= TWICE_MAX]
    print("\nSecond reading of %d partitions to compare ..." % len(small), flush=True)
    two = os.path.join(d, "second")
    shutil.rmtree(two, ignore_errors=True)      # only ever made here
    os.mkdir(two)
    if os.path.exists(os.path.join(d, ".state")):
        shutil.copy(os.path.join(d, ".state"), two)
    mtk(d, "rl", "--skip", ",".join(n for n in size if n not in small), "second")
    differ = [n for n in small if not os.path.exists(C.path(two, n)) or C.sha256(C.path(two, n)) != C.sha256(C.path(d, n))]
    mtk(d, "reset")
    shutil.rmtree(two)
    drop_state(d)
    if differ:
        for n in differ:
            os.remove(C.path(d, n))             # read again by the next run
        raise C.BackupError("two readings differ: %s. Try another cable or port, then run the same command again"
                            % ", ".join(differ))
    print("Both readings are identical. Writing the checksums ...", flush=True)
    if not show(C.check_backup(d)):
        return False
    files = sorted(os.path.basename(f) for f in glob.glob(os.path.join(glob.escape(d), "*.bin")))
    with open(os.path.join(d, SUMS + ".new"), "w") as f:
        for n in files:
            f.write("%s  %s\n" % (C.sha256(os.path.join(d, n)), n))
        f.flush()
        os.fsync(f.fileno())
    os.replace(os.path.join(d, SUMS + ".new"), os.path.join(d, SUMS))
    print("\nThe backup is complete: %s\nCopy it to a second disk: it is the only way back to Android.\n"
          "It holds the reader's identity: keep it private. The reader can be disconnected and switched on." % d)
    return True


def verify(d):
    ok = show(C.check_backup(d))
    sums = os.path.join(d, SUMS)
    if not os.path.exists(sums):
        say(C.STOP, "no checksums: the backup was not finished. Run 'backup' again")
        return False
    want = dict(reversed(x.split("  ", 1)) for x in open(sums).read().splitlines())
    need = {n + ".bin" for n in C.sizes(C.table(d)[1]) if n not in C.NOT_READ} | {"boot1.bin", "boot2.bin"}
    bad = sorted(need - set(want))
    for n, s in want.items():
        if os.path.basename(n) != n or not os.path.exists(os.path.join(d, n)) or C.sha256(os.path.join(d, n)) != s:
            bad.append(n)
    say(C.STOP if bad else C.OK, "changed or missing: " + ", ".join(bad) if bad else "%d checksums match" % len(want))
    return ok and not bad


def report(d, out):
    rep, results = C.check_compat(d)
    ok = show(results)
    print("\nThis reader can run the system, as far as the backup shows." if ok else
          "\nThis reader is NOT supported (see STOP above). Nothing was changed on it.")
    if out:
        with open(out, "w") as f:
            json.dump({"supported": ok, **rep}, f, indent=1)
            f.write("\n")
        print("Report for the project: %s (no serial number, address or key in it)" % out)
    return ok


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    sub.add_parser("check")
    for c in ("backup", "verify", "report"):
        p = sub.add_parser(c)
        p.add_argument("dir")
        if c == "report":
            p.add_argument("-o", "--out")
    a = ap.parse_args(argv)
    try:
        if a.cmd == "check":
            ok = check()
        elif a.cmd == "report":
            ok = report(a.dir, a.out)
        else:
            ok = {"backup": backup, "verify": verify}[a.cmd](os.path.abspath(a.dir))
    except (C.BackupError, OSError) as e:
        print("STOP: %s" % e, file=sys.stderr)
        return 1
    except KeyboardInterrupt:
        print("\nInterrupted. Run the same command again to go on.", file=sys.stderr)
        return 1
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
