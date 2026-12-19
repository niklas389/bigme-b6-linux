#!/usr/bin/env python3
"""Self-test of tools/patch_regen.py: --init stores the unpatched files, an edit inside an old hunk and one
elsewhere end up in the patch, untouched sections keep their text, the result reverse-applies to the tree."""
import os
import subprocess
import sys
import tempfile

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
import patch_regen  # noqa: E402


def w(path, text):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    open(path, "w").write(text)


def main():
    with tempfile.TemporaryDirectory() as t:
        tree, base, patch = os.path.join(t, "tree"), os.path.join(t, "base"), os.path.join(t, "x.patch")
        orig = {"drv/a.c": "".join("line %d\n" % i for i in range(40)), "drv/b.c": "one\ntwo\nthree\n"}
        for d in ("a", "b"):
            for rel, text in orig.items():
                w(os.path.join(t, "mk", d, rel), text)
        w(os.path.join(t, "mk", "b", "drv/a.c"), orig["drv/a.c"].replace("line 10\n", "line 10\nadded A\n"))
        w(os.path.join(t, "mk", "b", "drv/b.c"), "one\ntwo changed\nthree\n")
        w(os.path.join(t, "mk", "b", "drv/new.c"), "brand new\n")
        r = subprocess.run(["diff", "-urN", "a", "b"], cwd=os.path.join(t, "mk"), capture_output=True, text=True)
        open(patch, "w").write(r.stdout)
        assert r.stdout.count("diff -urN ") == 3
        for rel in list(orig) + ["drv/new.c"]:
            w(os.path.join(tree, rel), open(os.path.join(t, "mk", "b", rel)).read())
        old = open(patch).read()
        # without --init: refused
        try:
            patch_regen.regen(patch, tree, base)
            raise AssertionError("regen without unpatched copies must fail")
        except SystemExit as e:
            assert "--init" in str(e)
        assert patch_regen.regen(patch, tree, base, init=True) == []
        assert open(os.path.join(base, "a", "drv/a.c")).read() == orig["drv/a.c"]
        assert open(os.path.join(base, "a", "drv/b.c")).read() == orig["drv/b.c"]
        assert not os.path.exists(os.path.join(base, "a", "drv/new.c"))
        assert patch_regen.regen(patch, tree, base) == [] and open(patch).read() == old    # nothing edited
        # an edit inside the old hunk (reversing the old patch on this file would fail) and one far from it
        a = open(os.path.join(tree, "drv/a.c")).read().replace("added A\n", "added A, edited\n").replace("line 30\n", "line 30 x\n")
        w(os.path.join(tree, "drv/a.c"), a)
        w(os.path.join(tree, "drv/new.c"), "brand new\nsecond line\n")
        assert patch_regen.regen(patch, tree, base) == ["drv/a.c", "drv/new.c"]
        new = open(patch).read()
        assert "+added A, edited" in new and "+line 30 x" in new and "+second line" in new
        sec = lambda text, rel: [s for s in patch_regen.sections(text) if s.startswith("diff -urN a/%s " % rel)][0]
        assert sec(new, "drv/b.c") == sec(old, "drv/b.c")                                  # untouched: same text
        assert not os.path.exists(os.path.join(base, "b"))
        r = subprocess.run(["patch", "-d", tree, "-p1", "-R", "-s", "-f", "--dry-run"], input=new, text=True)
        assert r.returncode == 0
        # command line
        r = subprocess.run([sys.executable, os.path.join(os.path.dirname(patch_regen.__file__), "patch_regen.py"),
                            patch, "--tree", tree, "--base", base], capture_output=True, text=True)
        assert r.returncode == 0 and r.stdout == "", r
        # a tree file back at its unpatched state: refused, patch kept
        w(os.path.join(tree, "drv/b.c"), orig["drv/b.c"])
        try:
            patch_regen.regen(patch, tree, base)
            raise AssertionError("vanishing section must fail")
        except SystemExit as e:
            assert "drv/b.c" in str(e)
        assert open(patch).read() == new
    print("patch_regen self-test OK")


if __name__ == "__main__":
    main()
