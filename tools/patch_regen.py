#!/usr/bin/env python3
"""Rewrite a kernel patch of mainline/patches from the kernel tree it is applied to.

Usage: tools/patch_regen.py PATCH [--init] [--tree DIR] [--base DIR]

The patches are plain `diff -urN a/FILE b/FILE` sections. Editing the tree and diffing needs the unpatched
files, and reversing the old patch on an edited file fails as soon as an edit touches a hunk. So:

  --init   while the tree holds exactly the patch's state (mainline/build.sh has applied it, nothing edited):
           store the unpatched version of every file of PATCH under BASE/a/
  (none)   after editing files in the tree: rewrite the sections of PATCH whose diff changed (BASE/a/FILE against
           the tree's FILE); unchanged sections keep their text, time stamps included

Defaults: tree work/src/mainline/linux-7.3.8, base work/src/mainline/pristine (both outside git). Only files the
patch already names are looked at; a new file needs its section added by hand once (`diff -urN` against /dev/null).
Run tools/tests/test_mainline_patches.py afterwards (patches must still reverse-apply and not share context).
"""
import os
import re
import shutil
import subprocess
import sys

REPO = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..")


def sections(text):
    return re.split(r"(?m)^(?=diff -urN )", text)


def body(section):
    """The section without the ---/+++ lines (their time stamps differ on every diff run)."""
    return [l for l in section.split("\n") if not l.startswith(("--- ", "+++ "))]


def regen(patch, tree, base, init=False):
    changed = []
    out = []
    for part in sections(open(patch).read()):
        if not part.startswith("diff -urN "):
            out.append(part)
            continue
        rel = part.split("\n")[0].split(" b/", 1)[1]
        new_file = bool(re.search(r"(?m)^@@ -0,0 ", part))
        a = os.path.join(base, "a", rel)
        if init:
            os.makedirs(os.path.dirname(a), exist_ok=True)
            if new_file:
                if os.path.exists(a):
                    os.remove(a)
            else:
                shutil.copy(os.path.join(tree, rel), a)
                subprocess.run(["patch", "-d", os.path.join(base, "a"), "-p1", "-R", "-s", "-f"], input=part,
                               text=True, check=True)
            continue
        if not new_file and not os.path.exists(a):
            raise SystemExit("no unpatched copy of %s under %s: run --init on an unedited tree first" % (rel, base))
        b = os.path.join(base, "b", rel)
        os.makedirs(os.path.dirname(b), exist_ok=True)
        shutil.copy(os.path.join(tree, rel), b)
        r = subprocess.run(["diff", "-urN", "a/" + rel, "b/" + rel], cwd=base, capture_output=True, text=True)
        if r.returncode not in (0, 1):
            raise SystemExit("diff failed for %s: %s" % (rel, r.stderr))
        if r.returncode == 0:
            raise SystemExit("%s: the tree file equals the unpatched one (section would vanish)" % rel)
        new = "diff -urN a/%s b/%s\n%s" % (rel, rel, r.stdout)
        if body(new) != body(part):
            changed.append(rel)
            out.append(new)
        else:
            out.append(part)
    if not init:
        shutil.rmtree(os.path.join(base, "b"), ignore_errors=True)
        if changed:
            open(patch, "w").write("".join(out))
    return changed


def main(argv):
    args = [a for a in argv if not a.startswith("--")]
    opt = lambda name, default: argv[argv.index(name) + 1] if name in argv else default
    tree = opt("--tree", os.path.join(REPO, "work", "src", "mainline", "linux-7.3.8"))
    base = opt("--base", os.path.join(REPO, "work", "src", "mainline", "pristine"))
    args = [a for a in args if a not in (tree, base)]
    if len(args) != 1:
        raise SystemExit(__doc__)
    init = "--init" in argv
    changed = regen(args[0], tree, base, init)
    if init:
        print("unpatched copies stored under %s" % os.path.join(base, "a"))
    for rel in changed:
        print("changed:", rel)


if __name__ == "__main__":
    main(sys.argv[1:])
