#!/usr/bin/env python3
"""Self-test for tools/src_fingerprint.py: a synthetic git repository with three commits and two fake modules
(no network, no device). Checks both modes, the multi-line statement window and the subdirectory layout."""
import os
import subprocess
import sys
import tempfile

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))
import src_fingerprint as sf  # noqa: E402


def sh(cwd, *a):
    subprocess.run(a, cwd=cwd, check=True, capture_output=True,
                   env={**os.environ, "GIT_AUTHOR_NAME": "t", "GIT_AUTHOR_EMAIL": "t@t", "GIT_COMMITTER_NAME": "t",
                        "GIT_COMMITTER_EMAIL": "t@t", "GIT_AUTHOR_DATE": "2020-01-01T00:00:00",
                        "GIT_COMMITTER_DATE": "2020-01-01T00:00:00"})


def commit(repo, files, msg):
    for p, text in files.items():
        os.makedirs(os.path.dirname(os.path.join(repo, p)) or repo, exist_ok=True)
        open(os.path.join(repo, p), "w").write(text)
    sh(repo, "git", "add", "-A")
    sh(repo, "git", "commit", "-q", "-m", msg)
    return subprocess.run(["git", "rev-parse", "HEAD"], cwd=repo, capture_output=True, text=True).stdout.strip()


def main():
    with tempfile.TemporaryDirectory() as d:
        repo = os.path.join(d, "r")
        os.makedirs(repo)
        sh(repo, "git", "init", "-q")
        # v1: allocation at line 6 (outside the window); v2 (built): allocation spans lines 3-4, marker records line 4; v3: moved again
        v1 = commit(repo, {"nic/a.c": 'x\ny\nz\nw\nv\np = kalMemAlloc(1);\nlog("first message here");\n'}, "v1")
        v2 = commit(repo, {"nic/a.c": 'x\ny\np = cmdBufAllocateCmdInfo(a,\n\tb);\nlog("second message here");\n'},
                    "v2")
        v3 = commit(repo, {"nic/a.c": 'x\ny\nz\nw\nv\nq\np = kalMemAlloc(1);\n'}, "v3")
        # another layout in a branch: driver below gen4m/
        sh(repo, "git", "checkout", "-q", "-b", "sub", v1)
        sh(repo, "git", "rm", "-q", "-r", "nic")
        vs = commit(repo, {"gen4m/nic/a.c": 'x\ny\np = kalMemAlloc(\n\t1);\n'}, "sub")
        ko = os.path.join(d, "m.ko")
        open(ko, "wb").write(b"\x00/build/x/vendor/connectivity/wlan/core/gen4m/nic/a.c:4\x00"
                             b"[%u]%s:(INIT INFO) second message here\x00junk\x00")
        strs, paths = sf.module_strings(ko), sf.repo_paths(repo)
        pairs = sf.line_pairs(strs, paths)
        assert ("nic/a.c", 4) in pairs and ("gen4m/nic/a.c", 4) in pairs, pairs
        res, n = sf.score(repo, "lines", pairs, [], paths)
        assert n == 4
        sc = {r: s for s, r in res}
        assert sc[v2] == 1 and sc[vs] == 1 and sc[v1] == 0 and sc[v3] == 0, sc
        lits = sf.literal_set(strs)
        assert "second message here" in lits, lits
        res, _ = sf.score(repo, "strings", [], lits, paths)
        sc = {r: s for s, r in res}
        assert sc[v2] == 1 and sc[v1] == 0 and sc[v3] == 0, sc
    print("src_fingerprint self-test OK")


if __name__ == "__main__":
    main()
