#!/usr/bin/env python3
"""Self-test for our umtprd package (rootfs/umtp/APKBUILD, tools/abuild-chroot.sh):
- shell syntax of tools/abuild-chroot.sh;
- every local source of the recipe is listed in sha512sums with its current hash (abuild would
  refuse the build otherwise);
- with the pinned upstream tarball (UMTP_TARBALL, default work/src/umtp/<commit>.tar.gz) present:
  the patches apply to it. Skipped otherwise."""
import hashlib
import os
import re
import subprocess
import sys
import tarfile
import tempfile

REPO = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
RECIPE = os.path.join(REPO, "rootfs", "umtp")


def main():
    subprocess.run(["bash", "-n", os.path.join(REPO, "tools", "abuild-chroot.sh")], check=True)
    apkbuild = open(os.path.join(RECIPE, "APKBUILD")).read()
    commit = re.search(r"^_commit=([0-9a-f]{40})$", apkbuild, re.M).group(1)
    source = re.search(r'^source="(.*?)"', apkbuild, re.M | re.S).group(1).split()
    sums = dict(reversed(l.split()) for l in re.search(r'^sha512sums="(.*?)"', apkbuild, re.M | re.S)
                .group(1).strip().splitlines())
    local = [s for s in source if "://" not in s]
    assert local, source
    for f in local:
        h = hashlib.sha512(open(os.path.join(RECIPE, f), "rb").read()).hexdigest()
        assert sums.get(f) == h, "sha512sums out of date for " + f
    patches = [f for f in local if f.endswith(".patch")]
    tarball = os.environ.get("UMTP_TARBALL", os.path.join(REPO, "work", "src", "umtp", commit + ".tar.gz"))
    if not os.path.exists(tarball):
        print("umtp recipe self-test OK (patch apply SKIPPED: no %s)" % tarball)
        return
    with tempfile.TemporaryDirectory() as t:
        with tarfile.open(tarball) as tf:
            tf.extractall(t, filter="data")
        src = os.path.join(t, "uMTP-Responder-" + commit)
        for p in patches:
            subprocess.run(["patch", "-p1", "-s", "-i", os.path.join(RECIPE, p)], cwd=src, check=True)
    print("umtp recipe self-test OK")


if __name__ == "__main__":
    sys.exit(main())
