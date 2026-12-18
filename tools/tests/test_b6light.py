#!/usr/bin/env python3
"""Self-test for initramfs/b6light.c: argument parsing and ioctl numbers (dry run), the kept "on" and
"last" values (-t leaves "last" alone), restore at boot (only if not set since boot, nothing without a
kept value), presets (apply, remember changes, reset), error on a device that is not the LM3630A, cross build."""
import os
import shutil
import subprocess
import tempfile

SRC = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "initramfs", "b6light.c")


def run(exe, *args):
    return subprocess.run([exe, *args], capture_output=True, text=True)


def main():
    if not shutil.which("cc"):
        print("b6light self-test SKIPPED (no host cc)")
        return
    with tempfile.TemporaryDirectory() as t:
        exe = os.path.join(t, "b6light")
        subprocess.run(["cc", "-O1", "-Wall", "-Wextra", "-Werror", "-o", exe, SRC], check=True)
        os.environ["B6LIGHT_SYSFS"] = os.path.join(t, "nosysfs")  # host: never the laptop's own backlight
        assert run(exe, "-n", "cold", "40").stdout == "ioctl 0x7901 40\n"
        assert run(exe, "-n", "warm", "255").stdout == "ioctl 0x7902 255\n"
        assert run(exe, "-n", "off").stdout == "ioctl 0x7901 0\nioctl 0x7902 0\n"
        # toggle: off when on; on again with the kept values, default 40/40 without any
        st = os.path.join(t, "light")
        env = dict(os.environ, B6LIGHT_STATE=st)
        tog = lambda: subprocess.run([exe, "-n", "toggle"], capture_output=True, text=True, env=env).stdout
        assert tog() == "ioctl 0x7901 40\nioctl 0x7902 40\n"           # nothing known
        with open(st, "w") as f:
            f.write("50 30\n")
        assert tog() == "ioctl 0x7901 0\nioctl 0x7902 0\n"             # on -> off
        with open(st, "w") as f:
            f.write("0 0\n")
        with open(st + ".on", "w") as f:
            f.write("50 30\n")
        assert tog() == "ioctl 0x7901 50\nioctl 0x7902 30\n"           # off -> the kept values
        assert subprocess.run([exe, "-n", "set", "12", "34"], capture_output=True, text=True,
                              env=env).stdout == "ioctl 0x7901 12\nioctl 0x7902 34\n"
        st_out = subprocess.run([exe, "status"], capture_output=True, text=True, env=env).stdout
        assert st_out == "cold 12 warm 34\non 12 34\n", st_out
        rd = lambda f: open(f).read() if os.path.exists(f) else ""
        assert rd(st + ".last") == "12 34\n"                                   # kept for the next boot
        subprocess.run([exe, "-n", "off"], capture_output=True, env=env)
        assert rd(st + ".last") == "0 0\n" and rd(st + ".on") == "12 34\n"   # off: "on" level kept
        # an unchanged level is not written again (b6-suspend's restore after a sleep waited for the eMMC)
        ino = os.stat(st + ".on").st_ino
        subprocess.run([exe, "-n", "-t", "set", "12", "34"], capture_output=True, env=env)
        assert os.stat(st + ".on").st_ino == ino and rd(st + ".on") == "12 34\n"
        subprocess.run([exe, "-n", "set", "70", "10"], capture_output=True, env=env)
        subprocess.run([exe, "-n", "-t", "off"], capture_output=True, env=env)  # sleep: not kept
        assert rd(st) == "0 0\n" and rd(st + ".last") == "70 10\n"
        # restore at boot: /run state gone -> the kept values; set since boot -> nothing; nothing kept -> off
        rest = lambda: subprocess.run([exe, "-n", "restore"], capture_output=True, text=True, env=env)
        os.unlink(st)
        r = rest()
        assert r.returncode == 0 and r.stdout == "ioctl 0x7901 70\nioctl 0x7902 10\n", r
        assert rd(st) == "70 10\n" and rd(st + ".last") == "70 10\n"
        assert rest().stdout == ""                                             # already set this boot
        os.unlink(st)
        open(st + ".last", "w").write("0 0\n")
        assert rest().stdout == "ioctl 0x7901 0\nioctl 0x7902 0\n"             # off before: off
        os.unlink(st)
        os.unlink(st + ".last")
        r = rest()
        assert r.returncode == 0 and r.stdout == "" and not os.path.exists(st), r
        # presets: defaults (Bigme's steps), none active; "preset" applies and activates; changes are
        # stored into the active one (not -t, not off); reset restores the defaults, light unchanged
        lt = lambda *a: subprocess.run([exe, "-n", *a], capture_output=True, text=True, env=env)
        assert lt("presets").stdout == "day 198 0\nevening 162 102\nnight 132 102\ncustom 198 0\n"
        lt("set", "50", "50")
        assert not os.path.exists(st + ".presets"), "stored without an active preset"
        assert lt("preset", "night").stdout == "ioctl 0x7901 132\nioctl 0x7902 102\n"
        assert rd(st) == "132 102\n" and "active night" in rd(st + ".presets")
        lt("set", "100", "20")
        lt("-t", "set", "5", "5")
        assert "night 100 20 active\n" in lt("presets").stdout, "-t stored into the preset"
        lt("set", "100", "20")
        lt("off")
        assert "night 100 20 active\n" in lt("presets").stdout, lt("presets").stdout
        lt("toggle")                                                          # on again: the night level
        assert rd(st) == "100 20\n", rd(st)
        assert lt("preset", "day").stdout == "ioctl 0x7901 198\nioctl 0x7902 0\n"
        assert lt("preset", "night").stdout == "ioctl 0x7901 100\nioctl 0x7902 20\n"   # remembered
        assert lt("preset", "reset").stdout == "" and rd(st) == "100 20\n"
        assert lt("presets").stdout == "day 198 0\nevening 162 102\nnight 132 102 active\ncustom 198 0\n"
        assert lt("preset", "bogus").returncode == 2 and lt("preset").returncode == 2
        for bad in (["set", "1"], ["set", "1", "256"], ["set", "x", "1"]):
            assert subprocess.run([exe, "-n", *bad], capture_output=True, env=env).returncode == 2, bad
        # a real (non-dry) change on a fake device keeps the "on" level: regular file -> ioctl fails,
        # so only the state files are checked through "status" above
        for bad in (["cold", "256"], ["warm", "-1"], ["cold", "x"], ["cold", ""]):
            assert run(exe, "-n", *bad).returncode == 2, bad
        for bad in ([], ["cold"], ["bogus"], ["off", "1"], ["restore", "1"]):
            assert run(exe, "-n", *bad).returncode == 2, bad
        r = run(exe, "-d", os.path.join(t, "nonexistent"), "cold", "1")
        assert r.returncode == 1 and "nonexistent" in r.stderr, r
        f = os.path.join(t, "plain")
        open(f, "w").close()
        r = run(exe, "-d", f, "cold", "1")              # regular file: ioctl fails with ENOTTY
        assert r.returncode == 1 and "ioctl 0x7901" in r.stderr, r
        # mainline backend: backlight class devices frontlight-cold/-warm get the values
        bl = os.path.join(t, "bl")
        for ch in ("cold", "warm"):
            os.makedirs(os.path.join(bl, "frontlight-" + ch))
            open(os.path.join(bl, "frontlight-" + ch, "brightness"), "w").write("0\n")
        envs = dict(os.environ, B6LIGHT_SYSFS=bl, B6LIGHT_STATE=os.path.join(t, "ml"))
        rd = lambda ch: open(os.path.join(bl, "frontlight-" + ch, "brightness")).read()
        r = subprocess.run([exe, "set", "198", "120"], capture_output=True, text=True, env=envs)
        assert r.returncode == 0 and rd("cold") == "198\n" and rd("warm") == "120\n", (r, rd("cold"), rd("warm"))
        r = subprocess.run([exe, "-d", f, "off"], capture_output=True, text=True, env=envs)
        assert r.returncode == 0 and rd("cold") == "0\n" and rd("warm") == "0\n", r
        r = subprocess.run([exe, "toggle"], capture_output=True, text=True, env=envs)   # back to the "on" level
        assert r.returncode == 0 and rd("cold") == "198\n", (r, rd("cold"))
        # fade: from the known levels in steps (at most 16), monotonic, ends at the target; -i: none
        envt = dict(envs, B6LIGHT_TRACE="1")
        subprocess.run([exe, "-i", "set", "0", "100"], capture_output=True, env=envt)
        r = subprocess.run([exe, "set", "160", "0"], capture_output=True, text=True, env=envt)
        steps = [l.split() for l in r.stderr.strip().split("\n")]
        assert r.returncode == 0 and steps[-1] == ["final", "160", "0"] and len(steps) == 16, r.stderr
        cs = [int(x[1]) for x in steps]
        ws = [int(x[2]) for x in steps]
        assert cs == sorted(cs) and ws == sorted(ws, reverse=True) and 0 < cs[0] < 160, steps
        assert rd("cold") == "160\n" and rd("warm") == "0\n"
        r = subprocess.run([exe, "set", "163", "0"], capture_output=True, text=True, env=envt)  # small: 3 steps
        assert r.stderr.strip().split("\n") == ["step 161 0", "step 162 0", "final 163 0"], r.stderr
        r = subprocess.run([exe, "-i", "off"], capture_output=True, text=True, env=envt)
        assert r.stderr == "final 0 0\n" and rd("cold") == "0\n", r.stderr
        if shutil.which("aarch64-linux-gnu-gcc"):
            subprocess.run(["aarch64-linux-gnu-gcc", "-static", "-Os", "-Wall", "-Wextra", "-Werror", "-o",
                            os.path.join(t, "arm"), SRC], check=True)
    print("b6light self-test OK")


if __name__ == "__main__":
    main()
