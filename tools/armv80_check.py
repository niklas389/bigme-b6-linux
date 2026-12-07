#!/usr/bin/env python3
"""Check aarch64 ELF files for instructions the B6's Cortex-A53 (ARMv8.0) lacks.

Flags ARMv8.1+ instructions (LSE atomics, RDM, dot product, complex FP, RCpc loads) that are not
guarded. GCC's outline atomics (-moutline-atomics, the default) contain LSE instructions behind a
runtime check of __aarch64_have_lse_atomics:
    ldrb w16, [x16, #...] ; cbz w16, <fallback> ; casal/ldaddal/... ; ret
Those are counted as guarded. Anything else would raise SIGILL on the device (seen with Alpine's
koreader package, docs/user-environment.md "KOReader port").

Usage: armv80_check.py [--objdump CMD] FILE_OR_DIR...   exit 1 if any unguarded instruction
"""
import os
import re
import subprocess
import sys

V81 = re.compile(r"^(cas|casa|casl|casal|casb|cash|casab|casah|caslb|caslh|casalb|casalh|casp|caspa|caspl|caspal|"
                 r"ld(add|clr|eor|set|smax|smin|umax|umin)(a|l|al)?(b|h)?|"
                 r"st(add|clr|eor|set|smax|smin|umax|umin)(l)?(b|h)?|"
                 r"swp(a|l|al)?(b|h)?|sqrdmlah|sqrdmlsh|sdot|udot|fcmla|fcadd|ldapr|ldaprb|ldaprh)$")
INSN = re.compile(r"^\s*[0-9a-f]+:\s+[0-9a-f]{8}\s+(\S+)\s*(.*)$")


def scan_text(text):
    """objdump -d output -> (guarded, unguarded list of (address line))"""
    guarded, bad = 0, []
    prev = []
    for line in text.splitlines():
        m = INSN.match(line)
        if not m:
            if line.strip().endswith(">:"):
                prev = []
            continue
        mnem, ops = m.group(1), m.group(2)
        if V81.match(mnem):
            if any(p[0] == "cbz" and p[1].startswith("w16,") for p in prev[-2:]):
                guarded += 1
            else:
                bad.append(line.strip())
        prev.append((mnem, ops))
        del prev[:-3]
    return guarded, bad


def is_aarch64_elf(path):
    try:
        with open(path, "rb") as f:
            h = f.read(20)
    except OSError:
        return False
    return len(h) == 20 and h[:4] == b"\x7fELF" and h[4] == 2 and int.from_bytes(h[18:20], "little") == 183


def files(args):
    for a in args:
        if os.path.isdir(a):
            for root, _, names in os.walk(a):
                for n in sorted(names):
                    p = os.path.join(root, n)
                    if not os.path.islink(p) and is_aarch64_elf(p):
                        yield p
        elif is_aarch64_elf(a):
            yield a


def selftest():
    good = """
0000000000001000 <__aarch64_ldadd4_acq_rel>:
    1000:\td0000230 \tadrp\tx16, 12b000 <x>
    1004:\t39466210 \tldrb\tw16, [x16, #408]
    1008:\t34000070 \tcbz\tw16, 1014 <x+0x14>
    100c:\tb8e00020 \tldaddal\tw0, w0, [x1]
    1010:\td65f03c0 \tret
"""
    bad = """
000000000002cc00 <hb_blob_reference>:
   2cc0c:\t34000061 \tcbz\tw1, 2cc18 <hb_blob_reference+0x18>
   2cc10:\t52800021 \tmov\tw1, #0x1
   2cc14:\tb8e10001 \tldaddal\tw1, w1, [x0]
   2cc18:\t4e809400 \tsdot\tv0.4s, v0.16b, v0.16b
   2cc1c:\tc8dffc00 \tldar\tx0, [x0]
   2cc20:\t88dffc00 \tldarb\tw0, [x0]
"""
    assert scan_text(good) == (1, []), scan_text(good)
    g, b = scan_text(bad)
    assert g == 0 and len(b) == 2 and "ldaddal" in b[0] and "sdot" in b[1], (g, b)
    assert not V81.match("ldar") and not V81.match("ldaxr") and not V81.match("stlxr") and V81.match("ldsetalh")
    print("armv80_check self-test OK")


def main(argv):
    if argv == ["--selftest"]:
        selftest()
        return 0
    objdump = os.environ.get("OBJDUMP", "aarch64-linux-gnu-objdump")
    if len(argv) >= 2 and argv[0] == "--objdump":
        objdump, argv = argv[1], argv[2:]
    if not argv:
        print(__doc__.strip().splitlines()[-1])
        return 2
    total_bad, n = 0, 0
    for p in files(argv):
        n += 1
        out = subprocess.run([objdump, "-d", p], capture_output=True, text=True).stdout
        g, bad = scan_text(out)
        if bad:
            total_bad += len(bad)
            print("%s: %d unguarded ARMv8.1+ instructions, e.g. %s" % (p, len(bad), bad[0]))
    print("%d ELF files, %d unguarded ARMv8.1+ instructions" % (n, total_bad))
    return 1 if total_bad else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
