"""Judge a backup of a Bigme B6: is it complete, and is this reader one our system can run on?

Everything is read from the backup's files (docs/installer.md steps 3 and 4); no device access, nothing is written
except a temporary copy of the vendor file system inside the backup directory. The report holds only the values
listed in REPORT_KEYS: no serial number, address, key or panel voltage.
"""
import hashlib
import os
import re
import struct
import subprocess
import sys
import tempfile
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "tools"))
import awf_dump  # noqa: E402
import b6_dither2  # noqa: E402
import gpt_split  # noqa: E402
import lpextract  # noqa: E402

SECTOR = 512
NOT_READ = ("userdata", "linux")   # 45 GiB, encrypted; Android makes it anew; linux = our own system
PANEL = "ED060KC6C1"
SPEED_BIN = 0x24                    # mainline/drivers/b6-cpufreq.c B6CF_SPEED_BIN
DRAM_TYPES = {3: "LPDDR3", 5: "LPDDR4", 6: "LPDDR4X"}   # low byte of the preloader's MDL type
DRAM = "LPDDR4X"                    # the power firmware variant b6-pm starts
PMIC_REVID = 0x66
VCOM_MIN, VCOM_MAX = -4500, -500    # mV, as mainline/drivers/b6-epd-pmic.c
# LK builds that have started the mainline kernel
LK_GOOD = ("20260114092211", "20260513214850")
FIRMWARE = {                        # the vendor files WiFi and Bluetooth need -> SHA-256 of the tested version
    "soc1_0_patch_mcu_1_1_hdr.bin": "0243d7c12a6de4b7294d08b90305af43fe28bf7cff72e631238399d62e782e96",
    "soc1_0_ram_mcu_1_1_hdr.bin": "cfd6280d9525957cd3a493cf3233529b672eb63e07880577b3687c24188e25f8",
    "soc1_0_ram_bt_1_1_hdr.bin": "b575be5a450a667ce6f33f1270156cb4815f76ed7784d32a0af06ba136ab2256",
    "soc1_0_ram_wifi_1_1_hdr.bin": "e5d35f802dcb6c43eda8a0e096d2adef00372b1956fbbe4f4c336110f6506273",
    "WIFI_RAM_CODE_soc1_0_1_1.bin": "308a3296e1a10059727d731f13213ca0f9be24772e50f28943ac3d02b65e5453",
    "WMT_SOC.cfg": "2c06f3094b65dcaf6b25987d54b34c690093299e9ce17ecbb30931483500af18",
}
MTK = bytes.fromhex("88168858")
MAGIC = {                           # first bytes of partitions with a known format
    "boot1": b"EMMC_BOOT", "boot2": b"EMMC_BOOT", "seccfg": b"MMMM", "waveform": MTK, "vcom": MTK, "logo": MTK,
}
SLOT_MAGIC = {"boot": b"ANDROID!", "dtbo": bytes.fromhex("d7b7ab1e"), "vbmeta": b"AVB0", "vbmeta_system": b"AVB0",
              "vbmeta_vendor": b"AVB0", "lk": MTK, "tee": MTK, "gz": MTK, "scp": MTK, "sspm": MTK, "spmfw": MTK}
REPORT_KEYS = ("layout", "disk_mib", "slot_b", "lk_a", "lk_b", "panel", "waveform_version", "vcom", "speed_bin",
               "memory", "panel_supply", "wifi_firmware", "vendor_build", "dither_map")
# partition, first sector, sectors: the table as Bigme ships it (identical in both dumps of the first reader)
STOCK = (
    ("boot_para", 64, 2048), ("para", 2112, 1024), ("expdb", 3136, 40960), ("frp", 44096, 2048),
    ("nvcfg", 46144, 65536), ("nvdata", 111680, 131072), ("md_udc", 242752, 46288), ("metadata", 289040, 65536),
    ("protect1", 354576, 16384), ("protect2", 370960, 22256), ("seccfg", 393216, 16384), ("sec1", 409600, 4096),
    ("proinfo", 413696, 6144), ("nvram", 419840, 131072), ("logo", 550912, 22528), ("md1img_a", 573440, 204800),
    ("spmfw_a", 778240, 2048), ("scp_a", 780288, 2048), ("sspm_a", 782336, 2048), ("gz_a", 784384, 32768),
    ("lk_a", 817152, 2048), ("boot_a", 819200, 65536), ("vendor_boot_a", 884736, 131072),
    ("init_boot_a", 1015808, 16384), ("dtbo_a", 1032192, 16384), ("tee_a", 1048576, 10240),
    ("vbmeta_a", 1058816, 16384), ("vbmeta_system_a", 1075200, 16384), ("vbmeta_vendor_a", 1091584, 22528),
    ("md1img_b", 1114112, 204800), ("spmfw_b", 1318912, 2048), ("scp_b", 1320960, 2048), ("sspm_b", 1323008, 2048),
    ("gz_b", 1325056, 32768), ("lk_b", 1357824, 2048), ("boot_b", 1359872, 65536), ("vendor_boot_b", 1425408, 131072),
    ("init_boot_b", 1556480, 16384), ("waveform", 1572864, 16384), ("dtbo_b", 1589248, 16384),
    ("tee_b", 1605632, 16384), ("super", 1622016, 25165824), ("vbmeta_b", 26787840, 16384),
    ("vbmeta_system_b", 26804224, 16384), ("vbmeta_vendor_b", 26820608, 16384), ("vcom", 26836992, 16384),
    ("userdata", 26853376, 95152064), ("otp", 122005440, 88064), ("flashinfo", 122093504, 32768),
)

OK, NOTE, STOP = "ok", "note", "STOP"


class BackupError(Exception):
    pass


def path(d, name):
    return os.path.join(d, name + ".bin")


def head(d, name, n, off=0):
    with open(path(d, name), "rb") as f:
        f.seek(off)
        return f.read(n)


def whole(d, name):
    with open(path(d, name), "rb") as f:
        return f.read()


def table(d):
    """(header, partitions) of the backup's partition table. mtkclient's gpt.bin lacks the last sector (entries
    125-128, unused): filled with zeros, which the table's own checksum confirms."""
    for name in ("gpt_primary", "gpt"):
        if os.path.exists(path(d, name)):
            raw = whole(d, name)
            break
    else:
        raise BackupError("no partition table in the backup")
    try:
        h, _, parts = gpt_split.load(raw[:34 * SECTOR].ljust(34 * SECTOR, b"\0"))
        gpt_split.check_layout(h, parts)
    except gpt_split.GptError as e:
        raise BackupError("partition table: %s" % e)
    return h, parts


def sizes(parts):
    return {p["name"]: (p["last"] - p["first"] + 1) * SECTOR for p in parts}


def is_zero(d, name):
    with open(path(d, name), "rb") as f:
        while b := f.read(1 << 20):
            if b.count(0) != len(b):
                return False
    return True


def missing(d, parts):
    """Partitions whose file is absent or has the wrong size (an aborted or short read)."""
    out = []
    for name, size in list(sizes(parts).items()) + [("boot1", None), ("boot2", None)]:
        if name in NOT_READ:
            continue
        have = os.path.getsize(path(d, name)) if os.path.exists(path(d, name)) else -1
        if have <= 0 or (size is not None and have != size) or have % SECTOR:
            out.append(name)
    return out


def sha256(p):
    h = hashlib.sha256()
    with open(p, "rb") as f:
        while b := f.read(4 << 20):
            h.update(b)
    return h.hexdigest()


def check_backup(d):
    """Step 3, everything but the checksums: list of (level, text)."""
    out = []
    h, parts = table(d)
    bad = missing(d, parts)
    if bad:
        return [(STOP, "missing or short: " + ", ".join(bad))]
    out.append((OK, "all %d partitions and both boot areas have the size the table names" % sum(n not in NOT_READ for n in sizes(parts))))
    if os.path.exists(path(d, "gpt_secondary")):
        try:
            gpt_split.load(whole(d, "gpt_primary"), whole(d, "gpt_secondary"))
            out.append((OK, "both copies of the partition table agree"))
        except (gpt_split.GptError, OSError) as e:
            out.append((STOP, "copy of the partition table: %s" % e))
    else:
        out.append((NOTE, "the second copy of the partition table was not read"))
    names = sizes(parts)
    wrong = [n for n, m in MAGIC.items() if head(d, n, len(m)) != m]
    for n, m in SLOT_MAGIC.items():
        for s in "ab":
            x = "%s_%s" % (n, s)
            if x in names and head(d, x, len(m)) != m and not (s == "b" and is_zero(d, x)):
                wrong.append(x)
    try:
        with open(path(d, "super"), "rb") as f:
            lpextract.parse_metadata(f, 0)
    except (ValueError, OSError):
        if "linux" not in names:            # there it is our rescue system
            wrong.append("super")
    out.append((STOP, "unexpected content: " + ", ".join(wrong)) if wrong else (OK, "contents have the expected formats"))
    if is_zero(d, "nvram"):
        out.append((STOP, "nvram is empty"))
    return out


def check_layout(h, parts):
    names = [p["name"] for p in parts]
    if "linux" in names:
        return "ours", STOP, "this reader has our partition layout already"
    got = [(p["name"], p["first"], p["last"] - p["first"] + 1) for p in sorted(parts, key=lambda p: p["first"])]
    if got == list(STOCK):
        return "stock", OK, "partition table is the known one"
    k = [n for n, _, _ in STOCK].index("userdata")
    if [n for n, _, _ in got] == [n for n, _, _ in STOCK] and got[:k] == list(STOCK[:k]):
        return "stock, other storage size", NOTE, "partition table is the known one on storage of another size"
    return "unknown", STOP, "partition table is not the known one"


def lk_build(d, name):
    m = re.search(rb"k65v1_64_bsp-[0-9a-f]+-\d{14}-(\d{14})", whole(d, name))
    return m.group(1).decode() if m else None


def vcom_mv(d):
    """The value of the vcom partition by the rules of mainline/init-test.c vcom_text(), or None."""
    b = head(d, "vcom", 0x400)
    if len(b) < 0x210 or b[:4] != MTK:
        return None
    n = struct.unpack_from("<I", b, 4)[0]
    if not 4 <= n <= 8:
        return None
    t = re.split(rb"[\0\r\n]", b[0x200:0x200 + n])[0]
    return int(t) if re.fullmatch(rb"-\d{3,}", t) else None


def boot_logs(d):
    """What the reader's own start logs (partition expdb) say about its chips."""
    b = whole(d, "expdb")
    bins = {int(x, 16) for x in re.findall(rb"Segment Code:0x([0-9A-Fa-f]+)", b)}
    models = {int(i): int(t, 16) for i, t in re.findall(rb"\[MDL\]index:(\d+), [^\r\n]*?type:([0-9A-Fa-f]+)", b)}
    mem = {models.get(int(i)) for i in re.findall(rb"found:1,i:(\d+)", b)}
    rev = {int(x, 16) for x in re.findall(rb"read_addr = 0x10, read_byte = 0x([0-9A-Fa-f]+)", b)}
    vcom = {int(x) for x in re.findall(rb"set vcom success vcom =(-\d+) mv", b)}
    return bins, mem, rev, vcom


def check_waveform(d):
    try:
        p = awf_dump.load(whole(d, "waveform"))
        info = awf_dump.parse(p)
    except (ValueError, struct.error, IndexError):
        return None, None, STOP, "waveform not readable"
    m = re.search(r"ED\d{3}[A-Z0-9]+", info["name"])
    panel = m.group(0) if m else "unknown"
    for b in info["blocks"]:
        for t in b["tables"]:
            if max(p[t["offset"] + 4:t["offset"] + 4 + t["frames"] * awf_dump.FRAME], default=0) > 2:
                return panel, info["version"], STOP, "waveform has invalid drive values"
    if PANEL not in info["name"]:
        return panel, info["version"], STOP, "panel %s: only %s is supported" % (panel, PANEL)
    return panel, info["version"], OK, "panel %s" % panel


def vendor_files(d, out):
    """The FIRMWARE files and build.prop from the vendor file system in super -> out. Needs debugfs (e2fsprogs)."""
    with open(path(d, "super"), "rb") as f:
        img = os.path.join(out, "vendor.img")
        for slot in (0, 1):
            try:
                parts = lpextract.parse_metadata(f, slot)["partitions"]
            except ValueError:
                continue
            for p in parts:
                if p["name"] in ("vendor_a", "vendor_b") and p["size"]:
                    lpextract.extract(f, p, img)
                    if lpextract.fs_type(img) != "ext4":
                        continue
                    for n in list(FIRMWARE) + ["build.prop"]:
                        src = "/build.prop" if n == "build.prop" else "/firmware/" + n
                        subprocess.run(["debugfs", "-R", "dump %s %s" % (src, n), "vendor.img"], cwd=out,
                                       stdin=subprocess.DEVNULL, capture_output=True)
                    os.remove(img)
                    if all(os.path.exists(os.path.join(out, n)) and os.path.getsize(os.path.join(out, n)) for n in FIRMWARE):
                        return True
    return False


def dither_map(d):
    """The type 2 dither map from one of the reader's own stock kernels, or None (that mode stays off then)."""
    for s in "ab":
        img = whole(d, "boot_" + s)
        if img[:8] != b"ANDROID!":
            continue
        ksize, page = struct.unpack_from("<I", img, 8)[0], struct.unpack_from("<I", img, 36)[0]
        k = img[page:page + ksize]
        if k[:2] == b"\x1f\x8b":
            try:
                k = zlib.decompressobj(31).decompress(k)
            except zlib.error:
                continue
        try:
            return b6_dither2.extract(k)
        except ValueError:
            continue
    return None


def check_compat(d):
    """Step 4: (report values, list of (level, text))."""
    rep, out = {}, []

    def add(key, val, level, text):
        rep[key] = val
        out.append((level, text))

    h, parts = table(d)
    add("layout", *check_layout(h, parts))
    rep["disk_mib"] = (h["alt"] + 1) // 2048
    names = sizes(parts)
    empty = [n for n in ("lk", "tee", "gz", "scp", "sspm", "spmfw", "boot", "dtbo", "vbmeta")
             if n + "_b" in names and is_zero(d, n + "_b")]
    if empty:
        add("slot_b", "empty", STOP, "the second boot slot is empty: install Bigme's current update in Android first")
    else:
        add("slot_b", "filled", OK, "both boot slots are filled")
    for s in "ab":
        b = lk_build(d, "lk_" + s)
        if b in LK_GOOD:
            add("lk_" + s, b, OK, "boot loader %s: known build %s" % (s.upper(), b))
        elif s == "b" and empty:
            rep["lk_b"] = b
        else:
            add("lk_" + s, b, STOP, "boot loader %s: build %s was never tested with our kernel" % (s.upper(), b or "unknown"))
    panel, ver, level, text = check_waveform(d)
    add("panel", panel, level, text)
    rep["waveform_version"] = ver
    bins, mem, rev, logged = boot_logs(d)
    mv = vcom_mv(d)
    if mv is None or not VCOM_MIN <= mv <= VCOM_MAX:
        add("vcom", "not valid", STOP, "the reader's panel voltage is not readable or not plausible")
    elif logged and logged != {mv}:
        add("vcom", "differs from the boot loader's", STOP, "panel voltage: partition and boot loader log differ")
    else:
        add("vcom", "valid", OK, "panel voltage readable" + (" and the one the boot loader sets" if logged else ""))
    again = " not in the start logs: start the reader once normally and repeat the backup of expdb"
    if bins == {SPEED_BIN}:
        add("speed_bin", "0x%x" % SPEED_BIN, OK, "processor grade 0x%x" % SPEED_BIN)
    else:
        v = "/".join("0x%x" % x for x in sorted(bins)) or "unknown"
        add("speed_bin", v, STOP, "processor grade" + (again if not bins else " %s: no voltage table for it" % v))
    kinds = {"unknown" if t is None else DRAM_TYPES.get(t & 0xff, "type 0x%x" % t) for t in mem}
    if kinds == {DRAM}:
        add("memory", DRAM, OK, "memory type " + DRAM)
    else:
        v = "/".join(sorted(kinds)) or "unknown"
        add("memory", v, STOP, "memory type" + (again if not kinds else " %s: not supported yet" % v))
    v = "/".join("0x%x" % x for x in sorted(rev)) or "unknown"
    add("panel_supply", v, OK if rev == {PMIC_REVID} else NOTE if not rev else STOP,
        "panel supply chip " + ("as known" if rev == {PMIC_REVID} else v))
    with tempfile.TemporaryDirectory(dir=d) as t:
        if vendor_files(d, t):
            same = all(sha256(os.path.join(t, n)) == s for n, s in FIRMWARE.items())
            add("wifi_firmware", "known" if same else "other version", OK if same else NOTE,
                "WiFi firmware found" + ("" if same else ", another version than the tested one"))
            prop = open(os.path.join(t, "build.prop"), errors="replace").read() \
                if os.path.exists(os.path.join(t, "build.prop")) else ""
            m = re.search(r"^ro\.vendor\.build\.version\.incremental=([\w.\-]{1,40})$", prop, re.M)
            rep["vendor_build"] = m.group(1) if m else "unknown"
        else:
            add("wifi_firmware", "missing", STOP, "WiFi firmware not found in the backup")
            rep["vendor_build"] = "unknown"
    got = dither_map(d) is not None
    add("dither_map", "found" if got else "missing", OK if got else NOTE,
        "dither map found" if got else "dither map not found: one drawing mode will be missing")
    assert set(rep) <= set(REPORT_KEYS)
    return rep, out
