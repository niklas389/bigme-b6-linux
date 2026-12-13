#!/usr/bin/env python3
"""Self-test for initramfs/b6peek.c (host build) against a sparse fake /dev/mem (B6PEEK_MEM):
usage errors and addresses outside the allowed display blocks exit 2 (the EPD I2C controller included);
DIS power off or a gated clock exits 3 without reading; allowed reads return the expected words;
a missing file exits 1; the source has no write path."""
import os
import re
import shutil
import struct
import subprocess
import tempfile

SRC = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "initramfs", "b6peek.c")
SPM, MMSYS, LARB0, RDMA0, DSI0, MIPI = 0x10006000, 0x14000000, 0x14003000, 0x1400D000, 0x14014000, 0x11C80000


def put(f, addr, val):
    f.seek(addr)
    f.write(struct.pack("<I", val))


def main():
    src = open(SRC).read()
    assert "O_RDONLY" in src and "PROT_READ" in src and not re.search(r"PROT_WRITE|O_RDWR|O_WRONLY", src)
    if not shutil.which("cc"):
        print("b6peek self-test SKIPPED (no host cc)")
        return
    with tempfile.TemporaryDirectory() as t:
        exe = os.path.join(t, "b6peek")
        subprocess.run(["cc", "-O1", "-Wall", "-Wextra", "-Werror", "-o", exe, SRC], check=True)
        mem = os.path.join(t, "mem")

        def setup(sta, cg):
            with open(mem, "wb") as f:
                f.truncate(0xbff70000)
                put(f, SPM + 0x180, sta)
                put(f, SPM + 0x184, sta)
                put(f, MMSYS + 0x100, cg)
                put(f, RDMA0 + 0xF00, 0x5A5A0000)
                put(f, RDMA0 + 0xF04, 0x5A5A0004)
                put(f, LARB0 + 0x388, 0x3)
                put(f, DSI0 + 0x4C, 0x2)
                put(f, MIPI + 0x2C, 0x54000000)
                put(f, 0x11200134, 0x00012345)   # musb flat EP3 RXMAXP/RXCSR word

        env = dict(os.environ, B6PEEK_MEM=mem)

        def run(*args):
            p = subprocess.run([exe, *args], env=env, capture_output=True, text=True)
            return p.returncode, p.stdout + p.stderr

        n = 0
        setup(0x4001C74E, 0xCF84005F)  # stock frame state: DIS on, RDMA/DSI/SMI clocks on
        for args, code, text in [
            ((), 2, "usage"),
            (("0x1400d002",), 2, "usage"),
            (("0x1400d000", "0"), 2, "usage"),
            (("0x1400d000", "1025"), 2, "usage"),
            (("0x11008000",), 2, "refused"),          # EPD I2C controller
            (("0x10205000",), 2, "refused"),          # M4U: not allowed
            (("0x14004000",), 2, "refused"),          # unlisted mmsys block
            (("0x1400dffc", "2"), 2, "refused"),      # crosses the block end
            (("0x1400df00", "2"), 0, "1400df00: 5a5a0000\n1400df04: 5a5a0004"),
            (("0x14003388",), 0, "14003388: 00000003"),
            (("0x1401404c",), 0, "1401404c: 00000002"),
            (("0x11c8002c",), 0, "11c8002c: 54000000"),
            (("0x1000c200", "4"), 0, "1000c200: 00000000"),   # apmixedsys (always on, no guard)
            (("0x10000ffc", "2"), 2, "refused"),               # topckgen end, crosses into infracfg_ao
            (("0x10002000",), 0, "10002000:"),                 # iocfg (pad config, always on)
            (("0x10002dfc", "2"), 2, "refused"),               # crosses the iocfg end
            (("0x11230000",), 2, "refused"),                   # eMMC host: clock gated between requests
            (("0x10200744",), 0, "10200744: 00000000"),       # mcucfg (DCM)
            (("0x1022d008",), 0, "1022d008: 00000000"),       # chn0_emi
            (("0x10201000",), 2, "refused"),                   # behind mcucfg
            (("0x10480044",), 0, "10480044: 00000000"),       # sspm mbox3 slot 17 (MCDI AP_READY)
            (("0x10480100",), 2, "refused"),                   # behind mbox3 (0x100)
            (("0x10012180",), 0, "10012180: 00000000"),       # dvfsrc
            (("0x11200134",), 0, "11200134: 00012345"),       # musb EP3 RXCSR (block starts inside a page)
            (("0x1120002c",), 2, "refused"),                   # musb FIFO data register: reads pop data
            (("0x112001fc", "2"), 2, "refused"),               # behind the CSR window
            (("0x11cc086c",), 0, "11cc086c: 00000000"),       # USB2 T-PHY port bank (u2phy, DTM1)
            (("0x11cc08fc", "2"), 2, "refused"),               # crosses the u2phy end (0x100)
            (("0xbff30000", "1024"), 0, "bff30ffc: 00000000"),  # ATF log buffer, 4 KiB chunk
            (("0xbff6fffc",), 0, "bff6fffc: 00000000"),       # ATF log end
            (("0xbff70000",), 2, "refused"),                   # behind the ATF log
        ]:
            assert run(*args)[0] == code and text in run(*args)[1], (args, run(*args))
            n += 1
        setup(0x4001C746, 0)  # DIS off
        for args, code, text in [(("0x1400df00",), 3, "DIS power domain off"),
                                 (("0x14000100",), 3, "DIS power domain off"),
                                 (("0x11c8002c",), 0, "54000000"),
                                 (("0x10006180",), 0, "4001c746")]:
            assert run(*args)[0] == code and text in run(*args)[1], (args, run(*args))
            n += 1
        setup(0x4001C74E, (1 << 20) | (1 << 10))  # larb0 and RDMA0 clocks gated
        for args, code, text in [(("0x14003388",), 3, "clock gated"),
                                 (("0x1400df00",), 3, "clock gated"),
                                 (("0x1401404c",), 0, "00000002"),
                                 (("0x14000100",), 0, "00100400")]:
            assert run(*args)[0] == code and text in run(*args)[1], (args, run(*args))
            n += 1
        p = subprocess.run([exe, "0x1400d000"], env=dict(os.environ, B6PEEK_MEM=os.path.join(t, "no")),
                           capture_output=True, text=True)
        assert p.returncode == 1
    print("b6peek self-test OK (%d cases)" % (n + 1))


if __name__ == "__main__":
    main()
