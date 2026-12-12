#!/usr/bin/env python3
"""Static self-test for the cover (hall) switch in the mainline DT: GPIO5 as stock (dtbo fragment 68), polarity as
measured on #135 (open 1, closed 0), SW_LID, wake only on opening."""
import os
import re

REPO = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")


def main():
    dts = open(os.path.join(REPO, "mainline", "dts", "mt6765-bigme-b6.dts")).read()
    code = re.sub(r"/\*.*?\*/", "", dts, flags=re.S)
    assert "#include <dt-bindings/input/input.h>" in code and "#include <dt-bindings/input/gpio-keys.h>" in code
    node = code[code.index("cover-switch {"):]
    node = node[:node.index("\t};\n")]
    for line in ('compatible = "gpio-keys";', "gpios = <&pio 5 GPIO_ACTIVE_LOW>;", "linux,input-type = <EV_SW>;",
                 "linux,code = <SW_LID>;", "debounce-interval = <5>;", "wakeup-source;",
                 "wakeup-event-action = <EV_ACT_DEASSERTED>;"):
        assert line in node, line
    assert code.count("<&pio 5 ") == 1		# GPIO5 has no other user
    assert "CONFIG_KEYBOARD_GPIO=y" in open(os.path.join(REPO, "mainline", "b6.config")).read().splitlines()
    print("b6 cover switch self-test OK")


if __name__ == "__main__":
    main()
