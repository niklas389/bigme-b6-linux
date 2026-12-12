#!/usr/bin/env python3
"""Self-test for mainline/patches/0026-usb-musb-keep-early-rx-packet.patch (MTP on mainline):
musb_ep_restart() must not flush the RX FIFO when a request is queued on an OUT endpoint (an OUT packet that
arrived before the request, or during the RXCSR read/write, was lost: umtprd's commands and data), but hand
the endpoint to rxstate(). rxstate() must stay a no-op in PIO mode without RXPKTRDY (no giveback unless a short
packet was read). With the kernel source in work/src/mainline/linux-*, checks that the patch is applied there
or applies cleanly."""
import glob
import os
import re
import subprocess
import sys

REPO = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")
P = os.path.join(REPO, "mainline", "patches", "0026-usb-musb-keep-early-rx-packet.patch")


def hunk_lines(patch, sign):
    return [l[1:] for l in patch.splitlines() if l.startswith(sign) and not l.startswith(sign * 3)]


def check_source(src):
    f = os.path.join(src, "drivers", "usb", "musb", "musb_gadget.c")
    s = open(f).read()
    m = re.search(r"\nvoid musb_ep_restart\(struct musb \*musb, struct musb_request \*req\)\n\{(.*?)\n\}\n", s, re.S)
    assert m, "musb_ep_restart not found"
    body = m.group(1)
    applied = "FLUSHFIFO" not in body and "rxstate(musb, req);" in body
    if not applied:
        r = subprocess.run(["patch", "-p1", "--dry-run", "-s"], cwd=src, stdin=open(P), capture_output=True)
        assert r.returncode == 0, r.stdout + r.stderr
    # rxstate: fifo_count starts at packet_sz; the final giveback only fires on a full request or a short packet
    rx = s[s.index("static void rxstate(struct musb *musb, struct musb_request *req)"):]
    rx = rx[:rx.index("\n}\n")]
    assert "fifo_count = musb_ep->packet_sz;" in rx
    assert "if (csr & MUSB_RXCSR_RXPKTRDY) {" in rx
    assert rx.rstrip().endswith("musb_g_giveback(musb_ep, request, 0);")
    assert "request->actual == request->length ||\n\t    fifo_count < musb_ep->packet_sz)" in rx
    return "applied" if applied else "applies"


def main():
    t = open(P).read()
    assert t.count("+++ b/drivers/usb/musb/musb_gadget.c") == 1 and t.count("\n@@ ") == 1
    removed, added = hunk_lines(t, "-"), hunk_lines(t, "+")
    assert any("MUSB_RXCSR_FLUSHFIFO" in l for l in removed)
    assert not any("FLUSHFIFO" in l for l in added)
    assert [l.strip() for l in added if not l.strip().startswith(("/*", "*", "*/"))] == ["rxstate(musb, req);"]
    note = "source not present"
    srcs = sorted(glob.glob(os.path.join(REPO, "work", "src", "mainline", "linux-*")))
    if srcs:
        note = check_source(srcs[-1])
    print(f"musb rx patch self-test OK ({note})")
    return 0


if __name__ == "__main__":
    sys.exit(main())
