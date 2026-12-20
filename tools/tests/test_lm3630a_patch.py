#!/usr/bin/env python3
"""Self-test for mainline/patches/0005-backlight-lm3630a-boost-ctrl-property.patch: the board's boost control
value from the DT, and (2026-12-20) the frontlight chip shut down by its enable pin during a system sleep: with
the pin high and both strings off the LM3630A drew 0.37 mA of the B6's sleep current. Static checks on the patch
text, the DT and, with the kernel source in work/src/mainline/linux-*, on the patched file."""
import glob
import os

REPO = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")
PATCH = os.path.join(REPO, "mainline", "patches", "0005-backlight-lm3630a-boost-ctrl-property.patch")
DTS = os.path.join(REPO, "mainline", "dts", "mt6765-bigme-b6.dts")


def added(patch):
    return "\n".join(l[1:] for l in patch.splitlines() if l.startswith("+") and not l.startswith("+++"))


def check(code):
    sus = code[code.index("static int lm3630a_suspend("):code.index("static int lm3630a_resume(")]
    res = code[code.index("static int lm3630a_resume("):code.index("static DEFINE_SIMPLE_DEV_PM_OPS")]
    # suspend: only the enable pin, low; nothing without the pin
    assert "if (pchip->enable_gpio)\n\t\tgpiod_set_value_cansleep(pchip->enable_gpio, 0);" in sus
    assert "lm3630a_write" not in sus and "lm3630a_update" not in sus
    # resume: pin high, the probe's chip setup (the registers were lost), then the brightness of both banks
    assert "if (!pchip->enable_gpio)\n\t\treturn 0;" in res
    assert res.index("gpiod_set_value_cansleep(pchip->enable_gpio, 1);") < res.index("lm3630a_chip_init(pchip)") \
        < res.index("backlight_update_status(pchip->bleda);") < res.index("backlight_update_status(pchip->bledb);")
    assert "if (pchip->bleda)" in res and "if (pchip->bledb)" in res
    assert "DEFINE_SIMPLE_DEV_PM_OPS(lm3630a_pm_ops, lm3630a_suspend, lm3630a_resume);" in code
    assert ".pm = pm_sleep_ptr(&lm3630a_pm_ops)," in code
    # boost control from the DT, the driver's value as the default
    assert 'device_property_read_u32(pchip->dev, "ti,boost-ctrl", &boost) || boost > 0xff' in code
    assert "boost = 0x38;" in code and "lm3630a_write(pchip, REG_BOOST, boost);" in code


def main():
    patch = open(PATCH).read()
    assert patch.count("+++ b/") == 1 and "+++ b/drivers/video/backlight/lm3630a_bl.c" in patch
    check(added(patch))
    dts = open(DTS).read()
    led = dts[dts.index("led-controller@36 {"):]
    led = led[:led.index("led@0 {")]
    assert 'compatible = "ti,lm3630a";' in led and "enable-gpios = <&pio 20 GPIO_ACTIVE_HIGH>;" in led
    assert "ti,boost-ctrl = <0x78>;" in led
    done = "patch text + DT"
    for src in glob.glob(os.path.join(REPO, "work", "src", "mainline", "linux-*", "drivers", "video", "backlight",
                                      "lm3630a_bl.c")):
        code = open(src).read()
        if "lm3630a_suspend" in code:		# the tree has the patch applied
            check(code)
            # the setup the resume repeats starts with the chip's start-up wait
            init = code[code.index("static int lm3630a_chip_init("):]
            assert init.index("usleep_range(1000, 2000);") < init.index("lm3630a_write(")
            done += " + patched source"
    print("test_lm3630a_patch OK (%s)" % done)


if __name__ == "__main__":
    main()
