#!/usr/bin/env python3
"""Static self-test for the accelerometer (auto-rotate, docs/system-app.md Q7): SC7A20 at 0x18 on i2c2 (stock
overlay fragments 7/27; WHO_AM_I 0x11 read on the device), mainline st_accel, mount matrix as measured 2026-12-13
(device x and z flipped = stock direction 4), udev rule for 100 Hz, b6-system's orientation rule. The live
behaviour (thresholds, 3 reads, toggle, state file) runs in test_qt_system.py on a fake IIO device."""
import os
import re

REPO = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")


def rd(*p):
    return open(os.path.join(REPO, *p)).read()


def classify(x, y, z):
    """same rule as AutoRotate::classify (qt/system/autorotate.cpp): 0 upright, 1 keys left, 3 keys right"""
    inplane, total = (x * x + y * y) ** 0.5, (x * x + y * y + z * z) ** 0.5
    if total <= 0 or inplane < 0.45 * total:
        return -1
    if abs(y) >= 1.5 * abs(x):
        return 0 if y > 0 else -1
    if abs(x) >= 1.5 * abs(y):
        return 1 if x < 0 else 3
    return -1


def main():
    code = re.sub(r"/\*.*?\*/", "", rd("mainline", "dts", "mt6765-bigme-b6.dts"), flags=re.S)
    bus = code[code.index("&i2c_ap2 {"):]
    bus = bus[:bus.index("\n};\n")]
    node = bus[bus.index("accelerometer@18 {"):]
    node = node[:node.index("};")]
    assert 'compatible = "silan,sc7a20";' in node and "reg = <0x18>;" in node, node
    m = re.findall(r'"(-?\d)"', node[node.index("mount-matrix"):])
    assert m == ["-1", "0", "0", "0", "1", "0", "0", "0", "-1"], m
    cfg = rd("mainline", "b6.config").splitlines()
    for o in ("CONFIG_IIO=y", "CONFIG_IIO_ST_ACCEL_3AXIS=y", "CONFIG_IIO_ST_ACCEL_I2C_3AXIS=y"):
        assert o in cfg, o
    rule = rd("debian", "overlay", "etc", "udev", "rules.d", "60-b6-accel.rules")
    assert 'SUBSYSTEM=="iio", ATTR{name}=="sc7a20", ATTR{sampling_frequency}="100"' in rule
    # the device log of 2026-12-13 (raw sensor values) through the matrix: upright, keys left, flat
    mx = [int(v) for v in m]

    def dev(s):
        return [sum(mx[3 * i + j] * s[j] for j in range(3)) for i in range(3)]

    assert classify(*dev((-5, 1041, 26))) == 0
    assert classify(*dev((1036, -36, -42))) == 1
    assert classify(*dev((8, 17, -1015))) == -1
    assert classify(*dev((-1036, -36, -42))) == 3
    assert classify(*dev((0, -1040, 0))) == -1                  # upside down: no change
    assert classify(*dev((700, 700, 0))) == -1                  # diagonal: no decision
    src = rd("qt", "system", "autorotate.cpp")
    for s in ("inplane < 0.45 * total", "ay >= 1.5 * ax", "ax >= 1.5 * ay", "x < 0 ? EINKD_ROT_CW : EINKD_ROT_CCW",
              '"/mount_matrix"'):
        assert s in src, s
    print("b6 accelerometer self-test OK")


if __name__ == "__main__":
    main()
