#!/usr/bin/env python3
"""Self-test for tools/wmt_decode.py on synthetic b6wmttrace lines (frames as captured on V1, 2026-12-09)."""
import os
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
import wmt_decode as w  # noqa: E402

LINES = [
    "100 TX id 1 len 11 | 88 40 05 cd 01 07 01 00 04 aa bb <- x",
    "200 RX len 4 | 88 00 00 88 <- y",                                  # ack only
    "300 RX len 5 | 99 40 05 de 02 <- y",                               # split event
    "400 RX len 6 | 07 01 00 00 c5 9b <- y",
    "500 TX id 1 len 1000 | ff ff ff 1f 00 00 00 00 <- x",             # truncated raw chunk
    "600 TX id 1 len 13 | 88 40 09 d1 01 02 05 00 11 65 67 00 00 12 34",
    "700 NOTE armed",
]


def main():
    out = w.decode(LINES)
    assert [(d, p.hex(" ") if p else None) for _, d, p, _, _ in out] == [
        ("TX", "01 07 01 00 04"), ("RX", "02 07 01 00 00"), ("TX", None), ("TX", "01 02 05 00 11 65 67 00 00")], out
    assert out[0][0] == 0 and abs(out[3][0] - 0.0000005) < 1e-12
    assert out[2][3] == 1000
    assert w.name(out[0][2]) == "RESET" and w.name(out[1][2]) == "evt op 0x07 status 0"
    assert w.name(out[3][2]) == "SET_CHIP_ID"
    assert w.name(bytes.fromhex("01 10 04 00 1e 00 00 00")) == "COEX setting"
    assert w.name(bytes.fromhex("01 99 00 00")) == "op 0x99"
    print("wmt_decode self-test OK")


if __name__ == "__main__":
    main()
