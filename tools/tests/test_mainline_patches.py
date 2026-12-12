#!/usr/bin/env python3
"""Self-test for mainline/patches/*.patch: numbered, -p1 unified diffs; with the kernel source in
work/src/mainline/linux-* (patched by mainline/build.sh), every patch must reverse-apply there on its own.
build.sh skips a patch exactly when it reverse-applies, so a patch whose context a later patch changed (0006/0027,
2026-12-12) would otherwise be applied a second time. Without the source only the format is checked."""
import glob
import os
import re
import subprocess
import sys

REPO = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")


def main():
    patches = sorted(glob.glob(os.path.join(REPO, "mainline", "patches", "*.patch")))
    assert patches
    nums = [int(re.match(r"(\d{4})-", os.path.basename(p)).group(1)) for p in patches]
    assert len(set(nums)) == len(nums), "duplicate patch number"
    for p in patches:
        t = open(p).read()
        assert re.search(r"^\+\+\+ b/", t, re.M) and re.search(r"^@@ ", t, re.M), p
    srcs = sorted(glob.glob(os.path.join(REPO, "work", "src", "mainline", "linux-*")))
    if not srcs:
        print(f"mainline patches self-test OK ({len(patches)} patches, source not present)")
        return 0
    bad = []
    for p in patches:
        r = subprocess.run(["patch", "-d", srcs[-1], "-p1", "-R", "-s", "-f", "--dry-run"], stdin=open(p),
                           capture_output=True, text=True)
        if r.returncode:
            bad.append(os.path.basename(p))
    assert not bad, f"not reverse-applying on {srcs[-1]} (not applied, or context changed by a later patch): {bad}"
    leftovers = [f for f in glob.glob(os.path.join(srcs[-1], "**", "*.rej"), recursive=True)]
    assert not leftovers, f"patch rejects in the tree: {leftovers[:5]}"
    print(f"mainline patches self-test OK ({len(patches)} patches reverse-apply)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
