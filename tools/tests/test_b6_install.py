#!/usr/bin/env python3
"""Self-test for installer/b6_install.py and b6compat.py on a small made-up reader (disk image with the B6's
partition names) served by a stand-in for mtkclient: a full backup, resume after an interruption, short reads, a bit
error between two readings, another reader's directory, later damage, and every reason to refuse a reader.
B6_DUMP=DIR adds the check of a real dump (read only)."""
import contextlib
import io
import json
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path[:0] = [HERE, os.path.join(HERE, "..", "..", "installer")]
import b6_install as I  # noqa: E402
import b6compat as C  # noqa: E402
import test_awf_dump as TA  # noqa: E402
import test_gpt_split as TG  # noqa: E402
import test_lpextract as TL  # noqa: E402

SECRET = b"SERIALNUMBER123"
# mtkclient's behaviour (2.1.4): exit status 0 whatever happens, .state in its directory, gpt.bin with 33 sectors
FAKE = r'''#!/usr/bin/env python3
import json, os, struct, sys
R = os.environ["FAKE_READER"]
a = sys.argv[1:]
open(R + "/calls", "a").write(json.dumps(a) + "\n")
cfg = json.load(open(R + "/cfg"))
assert a[0] in ("rf", "rs", "rl", "reset"), "write or unknown command: %s" % a
d = a[-1] if a[0] == "rl" else "."
live = os.path.exists(R + "/session")
if cfg.get("absent"): sys.exit(0)
if not live:
    assert not os.path.exists(".state"), "stale .state: mtkclient crashes"
    open(R + "/session", "w")
elif a[0] != "reset":
    assert os.path.exists(os.path.join(d, ".state")), "connected without .state"
open(os.path.join(d, ".state"), "w").write("{}")
disk = open(R + "/disk", "rb")
def out(p, off, n, bad=False, short=False):
    disk.seek(off); b = disk.read(n)
    if bad: b = b[:-1] + bytes([b[-1] ^ 1])
    open(p, "wb").write(b[:len(b) // 2] if short else b)
if a[0] == "rf":
    assert a[1] == "--parttype"
    open(a[3], "wb").write(open(R + "/" + a[2], "rb").read())
elif a[0] == "rs":
    out(a[3], int(a[1]) * 512, int(a[2]) * 512)
elif a[0] == "rl":
    skip = a[a.index("--skip") + 1].split(",")
    disk.seek(1024); ents = disk.read(16384)
    out(d + "/gpt.bin", 0, 33 * 512)
    for i in range(128):
        e = ents[i * 128:i * 128 + 128]
        n = e[56:].decode("utf-16-le").rstrip("\0"); f, l = struct.unpack_from("<QQ", e, 32)
        if not n or n in skip: continue
        assert n not in ("userdata", "linux")
        if cfg.get("die_at") == n: sys.exit(0)
        out(d + "/" + n + ".bin", f * 512, (l - f + 1) * 512, cfg.get("flip") == n and d == "second", cfg.get("short") == n)
elif a[0] == "reset":
    os.remove(R + "/session")
    if os.path.exists(".state"): os.remove(".state")
'''
LOG = b"""[SegCode] Segment Code:0x24, PROJECT_CODE:0x0\r
[MDL]index:14, MR5:6, type:203, vender_id:13\r
[MDL]index:18, MR5:13, type:6, vender_id:13\r
found:1,i:18\r
I2c read ok: i2c_read read_addr = 0x10, read_byte = 0x66\r
[1234] set vcom success vcom =-1230 mv\r
"""


def mtkpart(name, data):
    return (C.MTK + struct.pack("<I", len(data)) + name).ljust(0x200, b"\0") + data


def lk(build):
    return mtkpart(b"lk", b"x" * 100 + b"k65v1_64_bsp-0123abc-20260101000000-" + build.encode() + b"\0")


def content(t):
    """partition -> bytes of a supported reader"""
    fw = os.path.join(t, "fwroot")
    os.makedirs(os.path.join(fw, "firmware"))
    for n in C.FIRMWARE:
        open(os.path.join(fw, "firmware", n), "wb").write(n.encode() * 50)
    open(os.path.join(fw, "build.prop"), "w").write("ro.x=1\nro.vendor.build.version.incremental=1700000000\n")
    img = os.path.join(t, "vendor.ext4")
    subprocess.run(["mke2fs", "-q", "-t", "ext4", "-d", fw, img, "1024k"], check=True, stdin=subprocess.DEVNULL,
                   stderr=subprocess.DEVNULL)
    v = open(img, "rb").read()
    sup = os.path.join(t, "super")
    TL.build(sup, [("vendor_a", [(len(v) // 512, 512)])])
    b = open(sup, "rb").read()
    wf = bytearray(TA.build())
    name = b"1_ED060KC6C1_T.awf"
    wf[1:1 + len(name)] = name
    c = {"super": b[:512 * 512] + v + b[512 * 512 + len(v):], "waveform": mtkpart(b"waveform", bytes(wf)),
         "vcom": mtkpart(b"vcom", b"-1230\n"), "expdb": b"\xff" * 100 + LOG, "nvram": SECRET, "proinfo": SECRET,
         "seccfg": b"MMMM", "logo": mtkpart(b"logo", b"L")}
    for s in "ab":
        c.update({"boot_" + s: b"ANDROID!".ljust(4096, b"\0"), "lk_" + s: lk(C.LK_GOOD[s == "b"])})
        for n, m in C.SLOT_MAGIC.items():
            c.setdefault("%s_%s" % (n, s), m + n.encode())
    return c


class Reader:
    def __init__(self, t, cont, **cfg):
        self.t = t
        self.d = os.path.join(t, "reader")
        os.makedirs(self.d, exist_ok=True)
        pos, parts, self.stock = 64, [], []
        for n, _, _ in C.STOCK:
            size = max(8, -(-len(cont.get(n, b"")) // 512))
            if n == "userdata":
                size = 4096
            parts.append((n, pos, pos + size - 1))
            self.stock.append((n, pos, size))
            pos += size
        TG.DISK = pos + 40
        pri, sec = TG.make_gpt(parts)
        with open(self.d + "/disk", "wb") as f:
            f.truncate(TG.DISK * 512)
            f.write(pri)
            f.seek((TG.DISK - 33) * 512)
            f.write(sec)
            for n, a, _ in parts:
                f.seek(a * 512)
                f.write(cont.get(n, b"\x01" + n.encode()))
        for b in ("boot1", "boot2"):
            open(self.d + "/" + b, "wb").write((b"EMMC_BOOT" + b.encode()).ljust(1024, b"\0"))
        self.cfg(**cfg)

    def cfg(self, **cfg):
        json.dump(cfg, open(self.d + "/cfg", "w"))
        if os.path.exists(self.d + "/session"):       # reader restarted
            os.remove(self.d + "/session")

    def calls(self):
        c = [json.loads(x) for x in open(self.d + "/calls")]
        os.remove(self.d + "/calls")
        return c


def run(*args):
    o, e = io.StringIO(), io.StringIO()
    with contextlib.redirect_stdout(o), contextlib.redirect_stderr(e):
        rc = I.main(list(args))
    return rc, o.getvalue() + e.getvalue()


def main():
    I.FREE_MIB = 1
    rows = list(C.STOCK)
    assert len(rows) == 49 and all(a[1] + a[2] <= b[1] for a, b in zip(rows, rows[1:]))
    with tempfile.TemporaryDirectory() as t:
        mtk = os.path.join(t, "mtk")
        open(mtk, "w").write(FAKE)
        os.chmod(mtk, 0o755)
        I.MTK = mtk
        cont = content(t)
        r = Reader(t, cont)
        os.environ["FAKE_READER"] = r.d
        C.STOCK = tuple(r.stock)
        C.FIRMWARE = {n: __import__("hashlib").sha256(n.encode() * 50).hexdigest() for n in C.FIRMWARE}
        b = os.path.join(t, "backup dir")             # a space in the path

        # no reader, then an interrupted run, then a short read; each time the same command goes on
        r.cfg(absent=True)
        rc, o = run("backup", b)
        assert rc == 1 and "no connection" in o, o
        r.cfg(die_at="tee_a")
        rc, o = run("backup", b)
        assert rc == 1 and "not read completely" in o and not os.path.exists(b + "/SHA256SUMS"), o
        assert run("verify", b)[0] == 1
        r.calls()
        r.cfg(short="gz_b")
        rc, o = run("backup", b)
        assert rc == 1 and "gz_b" in o, o
        skip = [c for c in r.calls() if c[0] == "rl"][0][2].split(",")
        assert "userdata" in skip and "boot_para" in skip and "tee_a" not in skip, skip      # only what is missing
        # a bit error in one of the two readings: that partition is read again, no checksums yet
        r.cfg(flip="scp_a")
        rc, o = run("backup", b)
        assert rc == 1 and "two readings differ: scp_a" in o and not os.path.exists(b + "/scp_a.bin"), o
        r.cfg()
        rc, o = run("backup", b)
        assert rc == 0 and "backup is complete" in o, o
        calls = r.calls()
        assert {c[0] for c in calls} <= {"rf", "rs", "rl", "reset"} and calls[-1] == ["reset"], calls
        assert os.stat(b).st_mode & 0o077 == 0
        assert not os.path.exists(b + "/second") and not os.path.exists(b + "/.state")
        disk = open(r.d + "/disk", "rb").read()
        for n, a, k in r.stock:
            if n == "userdata":
                assert not os.path.exists(C.path(b, n))
            else:
                assert C.whole(b, n) == disk[a * 512:(a + k) * 512], n
        assert subprocess.run(["sha256sum", "-c", "--quiet", "SHA256SUMS"], cwd=b).returncode == 0
        # complete: a further run only checks, no device access
        rc, o = run("backup", b)
        assert rc == 0 and "complete already" in o and not os.path.exists(r.d + "/calls"), o

        # the report: supported, and nothing that identifies the reader or its panel
        rep = os.path.join(t, "report.json")
        rc, o = run("report", b, "-o", rep)
        j = json.load(open(rep))
        assert rc == 0 and j["supported"] is True and j["layout"] == "stock" and j["wifi_firmware"] == "known", (o, j)
        assert set(j) == set(C.REPORT_KEYS) | {"supported"}, j
        for bad in ("1230", SECRET.decode()):
            assert bad not in o + json.dumps(j), bad
        assert j["dither_map"] == "missing" and j["vendor_build"] == "1700000000"
        assert not [x for x in os.listdir(b) if not x.endswith(".bin") and x != "SHA256SUMS"], os.listdir(b)

        # another reader, a foreign directory, later damage
        shutil.copytree(b, b + "2")
        os.remove(b + "2/SHA256SUMS")
        open(r.d + "/boot1", "ab").write(b"z" * 512)
        r.cfg()
        rc, o = run("backup", b + "2")
        assert rc == 1 and "another reader" in o, o
        rc, o = run("backup", r.d)
        assert rc == 1 and "holds no backup" in o, o
        with open(C.path(b, "proinfo"), "r+b") as f:
            f.write(b"X")
        rc, o = run("verify", b)
        assert rc == 1 and "proinfo.bin" in o, o
        with open(C.path(b, "proinfo"), "r+b") as f:
            f.write(SECRET[:1])
        assert run("verify", b)[0] == 0
        sums = open(b + "/SHA256SUMS").read()
        open(b + "/SHA256SUMS", "w").write("\n".join(x for x in sums.splitlines() if "super" not in x) + "\n")
        assert "super.bin" in run("verify", b)[1]     # a list without a partition does not pass

        # every reason to refuse
        def refuse(change, *want):
            x = os.path.join(t, "x")
            shutil.rmtree(x, ignore_errors=True)
            shutil.copytree(b, x)
            for n, data in change.items():
                size = os.path.getsize(C.path(x, n))
                open(C.path(x, n), "wb").write(data[:size].ljust(size, b"\0"))
            rc, o = run("report", x)
            assert rc == 1 and "NOT supported" in o and all(re.search("STOP +.*" + w, o) for w in want), (want, o)
        log = cont["expdb"]
        refuse({"tee_b": b"", "lk_b": b""}, "second boot slot is empty")
        refuse({"lk_a": lk("20270101000000")}, "boot loader A: build 20270101000000")
        refuse({"lk_a": mtkpart(b"lk", b"")}, "boot loader A: build unknown")
        refuse({"waveform": cont["waveform"].replace(b"ED060KC6C1", b"ED060XH2C1")}, "panel ED060XH2")
        refuse({"waveform": b"\xff" * 4096}, "waveform not readable")
        for v in (b"-9000\n", b"-10\n", b"1230\n", b"-12x0\n", b""):
            refuse({"vcom": mtkpart(b"vcom", v)}, "panel voltage")
        refuse({"vcom": mtkpart(b"vcom", b"-1240\n")}, "partition and boot loader log differ")
        refuse({"expdb": log.replace(b"0x24", b"0x03")}, "processor grade 0x3")
        refuse({"expdb": log.replace(b"i:18", b"i:14")}, "memory type LPDDR3")
        refuse({"expdb": log.replace(b"0x66", b"0x65")}, "panel supply chip 0x65")
        refuse({"expdb": b""}, "processor grade not in the start logs", "memory type not in the start logs")
        refuse({"super": b""}, "WiFi firmware not found")
        # another storage size passes with a note; our own or an unknown table does not
        h, parts = C.table(b)
        k = [p["name"] for p in parts].index("userdata")
        big = [dict(p) for p in parts]
        for p in big[k:]:
            p["last"] += 999
            p["first"] += 999 if p["name"] != "userdata" else 0
        assert C.check_layout(h, big)[1] == C.NOTE
        big[3]["last"] -= 1
        assert C.check_layout(h, big)[1] == C.STOP
        assert C.check_layout(h, parts + [dict(parts[k], name="linux", first=1 << 40)])[0] == "ours"

        # "check": the permission rule and the missing tool
        I.UDEV_DIRS = [t]
        rc, o = run("check")
        assert "no USB permission rule" in o, o
        open(t + "/70-x.rules", "w").write(I.UDEV + "\n")
        assert "USB permission for the reader is set up" in run("check")[1]
        I.MTK = os.path.join(t, "nothing")
        rc, o = run("check")
        assert rc == 1 and "install mtkclient" in o, o

    real = os.environ.get("B6_DUMP")
    if real:
        r = subprocess.run([sys.executable, os.path.join(HERE, "..", "..", "installer", "b6_install.py"), "report", real],
                           capture_output=True, text=True)
        assert r.returncode == 0 and "STOP" not in r.stdout, r.stdout
        print("real dump: supported")
    # the program has no way to write to a reader
    src = open(I.__file__).read()
    assert set(re.findall(r'\bmtk\((?:d|two), "(\w+)"', src)) == {"rf", "rs", "rl", "reset"} and src.count("subprocess.run(") == 2
    print("b6_install self-test OK")


if __name__ == "__main__":
    main()
