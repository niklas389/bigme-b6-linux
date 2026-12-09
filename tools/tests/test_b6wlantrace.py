#!/usr/bin/env python3
"""Static self-test for kmod/b6wlantrace (docs/wifi-mainline.md W4b): the module only observes and never keeps
key material.
- no device access of its own, buffers copied only with probe_kernel_read, pre-handlers only;
- probe argument positions match the gen4m prototypes (arm64: x0..x7, then the stack);
- secret-carrying commands are blanked before storage: CMD 0x07 key material (CMD_802_11_KEY offset 16, 32 bytes),
  CMD 0x3d, CMD 0xc2 and EXT 0x10 whole payload; IDs checked against the gen4m headers when present;
- with the stock module in work/, its two probe targets exist and their stack-argument loads match."""
import os
import re
import shutil
import subprocess

REPO = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")
GEN4M = os.path.join(REPO, "work", "src", "mtk-gpl", "connectivity", "wlan", "core", "gen4m", "include")
STOCK_KO = os.path.join(REPO, "work", "super", "vendor", "lib", "modules", "wlan_drv_gen4m.ko")


def secret_model(kind, cid, ext, length):
    """Python model of secret(): (offset, count) blanked."""
    if cid == 0x07:
        if kind == "SND":
            return (length - 64 + 16, 32) if length >= 64 else (0, length)
        return 16, 32
    if cid in (0x3d, 0xc2) or (cid == 0xed and kind != "SND" and ext == 0x10):
        return (4 if kind == "SND" else 0), length
    if kind == "SND" and cid == 0xed:
        return 4, length
    return 0, 0


def main():
    src = open(os.path.join(REPO, "kmod", "b6wlantrace", "b6wlantrace.c")).read()
    code = re.sub(r"/\*.*?\*/|//[^\n]*", "", src, flags=re.S)
    code_nostr = re.sub(r'"[^"\n]*"', '""', code)
    for bad in ("writel", "readl", "iowrite", "ioread", "ioremap", "regmap_", "memcpy", "copy_to_user",
                "post_handler", "fault_handler", "regs->regs[0] =", "regs->pc", "instruction_pointer_set",
                "kernel_write", "filp_open"):
        assert bad not in code_nostr, bad
    assert "probe_kernel_read(e->data, buf" in code
    probes = re.findall(r'\{ \.symbol_name = "(\w+)", \.pre_handler = (\w+) \}', code)
    assert probes == [("wlanSendSetQueryCmd", "h_cmd"), ("wlanSendSetQueryExtCmd", "h_ext"),
                      ("kalEnqueueCommand", "h_snd")], probes

    # argument positions: wlanSendSetQueryCmd(ad, cid, set, need, oid, done, timeout, len, buf, ...)
    #                     wlanSendSetQueryExtCmd(ad, cid, ext, set, need, oid, done, timeout, len, buf, ...)
    assert "log_cmd(regs, K_CMD, X(1), 0, X(2), X(3), (u32)X(7), (void *)stack_arg(regs, 0));" in code
    assert "log_cmd(regs, K_EXT, X(1), X(2), X(3), X(4), (u32)stack_arg(regs, 0), (void *)stack_arg(regs, 1));" in code
    # kalEnqueueCommand(glue, cmd_info): CMD_INFO offsets of the stock module
    for d in ("#define CI_LEN\t\t\t20", "#define CI_BUF\t\t\t24", "#define CI_CID\t\t\t73",
              "#define KEY_CMD_LEN\t\t64"):
        assert d in src, d
    assert "log_cmd(regs, K_SND, f[0], 0, f[1], f[2], len, (void *)buf);" in code
    assert "regs->sp + 8 * i" in code

    # blanking happens inside the locked record step, after the copy, before ev_n advances
    body = code[code.index("static void log_cmd("):]
    body = body[:body.index("\n}\n")]
    assert body.index("probe_kernel_read") < body.index("memset(e->data + ofs") < body.index("ev_n++")
    # the key material of a SND key packet (TX header + 64-byte CMD_802_11_KEY) is inside the blanked range
    hdr = 0x40
    ofs, n = secret_model("SND", 0x07, 0, hdr + 64)
    assert (ofs, n) == (hdr + 16, 32)
    assert secret_model("CMD", 0x07, 0, 64) == (16, 32)
    assert secret_model("SND", 0xed, 0x00, 80) == (4, 80) and secret_model("CMD", 0x12, 0, 116) == (0, 0)
    assert "#define KEY_MAT_OFS\t\t16" in src and "#define KEY_MAT_LEN\t\t32" in src
    assert "cid == CID_GTK_REKEY_DATA || cid == CID_PMKID || (cid == CID_EXT && kind != K_SND && ext == EXT_SECURITY_KEY)" in code
    assert "if (kind == K_SND && cid == CID_EXT) {" in code

    # IDs and the key layout against MediaTek's headers (work/, not committed)
    fw = os.path.join(GEN4M, "wsys_cmd_handler_fw.h")
    if os.path.exists(fw):
        h = open(fw).read()
        for name, val in (("CMD_ID_ADD_REMOVE_KEY", 0x07), ("CMD_ID_SET_GTK_REKEY_DATA", 0x3d),
                          ("CMD_ID_802_11_PMKID", 0xc2)):
            m = re.search(r"\b%s,\s*/\* 0x([0-9a-f]+)" % name, h)
            assert m and int(m.group(1), 16) == val, name
        key = re.search(r"struct CMD_802_11_KEY \{(.*?)\};", h, re.S).group(1)
        ofs = 0
        for typ, fld in re.findall(r"uint8_t\s+(\w+?)(\[\d+\])?;", key):
            if typ == "aucKeyMaterial":
                break
            ofs += int(fld[1:-1]) if fld else 1
        assert ofs == 16, ofs
        nce = open(os.path.join(GEN4M, "nic_cmd_event.h")).read()
        assert re.search(r"EXT_CMD_ID_SECURITY_ADDREMOVE_KEY = 0x10,", nce)

    # stock module: probe targets exist; stack arg 0 / 1 are read at entry sp (= x29 + 96 in both prologues)
    objdump = shutil.which("aarch64-linux-gnu-objdump")
    if os.path.exists(STOCK_KO) and objdump:
        for f, frame, loads in (("wlanSendSetQueryCmd", "0x90", ["#96]"]),
                                ("wlanSendSetQueryExtCmd", "0xa0", ["#96]", "#104]"])):
            d = subprocess.run([objdump, "-d", "--no-show-raw-insn", "--disassemble=" + f, STOCK_KO],
                               capture_output=True, text=True).stdout
            assert "<%s>:" % f in d, f
            assert "sub\tsp, sp, #%s" % frame in d, (f, frame)
            assert "add\tx29, sp, #0x%x" % (int(frame, 16) - 96) in d, f
            for l in loads:
                assert "[x29, " + l in d, (f, l)
    print("b6wlantrace self-test OK")


if __name__ == "__main__":
    main()
