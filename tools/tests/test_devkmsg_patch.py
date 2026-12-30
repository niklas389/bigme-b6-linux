#!/usr/bin/env python3
"""Self-test for mainline/patches/0035-printk-devkmsg-level.patch: records from printk.devkmsg_level up are skipped only
for read-write readers of /dev/kmsg (journald), nothing by default, never past a lost record; the driver reports a
failed panel update as a warning, so the filter of a good boot (b6-boot-ok.service, 5) keeps it."""
import os

REPO = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")


def main():
    p = open(os.path.join(REPO, "mainline", "patches", "0035-printk-devkmsg-level.patch")).read()
    add = "\n".join(l[1:] for l in p.splitlines() if l.startswith("+") and not l.startswith("+++"))
    assert "static int devkmsg_level = LOGLEVEL_DEBUG + 1;" in add
    assert "if (level > LOGLEVEL_DEBUG || !(file->f_mode & FMODE_WRITE))" in add
    assert "info.seq == seq && info.level >= level" in add
    assert add.count("devkmsg_skip(file, user)") == 2            # before the first look and in the wait condition
    drv = open(os.path.join(REPO, "mainline", "drivers", "mtk_eink.c")).read()
    assert 'if (!skipped && !ok)\n\t\tdrm_warn(e->drm, "b6eink: update %u failed' in drv
    print("devkmsg patch self-test OK")


if __name__ == "__main__":
    main()
