#!/usr/bin/env python3
"""Find the commit of a vendor source repository that a binary kernel module was built from.
Usage: tools/src_fingerprint.py MODULE.ko GIT_DIR [--mode lines|strings] [--top N]

  lines    (default when the module has them) "path/file.c:LINE" strings (__FILE__/__LINE__ of allocation macros,
           e.g. gen4m cmdBufAllocateCmdInfo/kalMemAlloc): a commit scores one point per pair whose source line, or
           one of the 3 lines before it (multi-line statements record the last line), contains "Alloc".
  strings  log/format strings of the module (>= 12 characters, gen4m/WMT log prefixes removed): a commit scores
           the number of those strings found in its .c/.h files.

Every commit reachable from any ref is scored; each distinct file version is read once (git cat-file --batch),
so 34k commits x 30 files take ~15 s. Read-only on the repository. Output: best commits with date, subject and
the branches that contain them. Used for MediaTek's connectivity modules (docs/vendor-sources.md).
"""
import collections
import re
import subprocess
import sys

LOG_PREFIX = re.compile(r"^(\[%u\]%s:\([A-Z0-9_]+ [A-Z]+\) |\[[A-Z-]+\]\[[A-Z]\]%s#?%d?: ?|%s:\s*)")


def git(gd, *args, inp=None):
    return subprocess.run(["git", "-C", gd, *args], input=inp, capture_output=True, check=True).stdout


def module_strings(path):
    data = open(path, "rb").read()
    return [m.decode("latin-1") for m in re.findall(rb"[\x20-\x7e]{6,}", data)]


def repo_paths(gd):
    out = git(gd, "log", "--all", "--name-only", "--format=").decode(errors="replace")
    return {l for l in out.split("\n") if l}


def line_pairs(strs, paths):
    """map build-path:line strings to repo-relative paths: every suffix that exists in the repository (some
    branches keep the driver in a subdirectory, e.g. gen4m/); a commit only has one of the layouts"""
    pairs = []
    for s in strs:
        for m in re.finditer(r"([A-Za-z0-9_./-]+\.[ch]):(\d+)", s):
            p = m.group(1).split("/")
            for i in range(len(p)):
                cand = "/".join(p[i:])
                if cand in paths:
                    pairs.append((cand, int(m.group(2))))
    return sorted(set(pairs))


def literal_set(strs):
    out = set()
    for s in strs:
        s = LOG_PREFIX.sub("", s).strip()
        s = s.rstrip("\\n").strip()
        if len(s) >= 12 and re.search(r"[A-Za-z]{4}", s) and '"' not in s and "\\" not in s:
            out.add(s)
    return sorted(out)


class Blobs:
    def __init__(self, gd):
        self.p = subprocess.Popen(["git", "-C", gd, "cat-file", "--batch"], stdin=subprocess.PIPE,
                                  stdout=subprocess.PIPE)

    def read(self, oid):
        self.p.stdin.write((oid + "\n").encode())
        self.p.stdin.flush()
        hdr = self.p.stdout.readline().split()
        data = self.p.stdout.read(int(hdr[2]))
        self.p.stdout.read(1)
        return data.decode(errors="replace")


def score(gd, mode, pairs, lits, paths):
    revs = git(gd, "rev-list", "--all").decode().split()
    if mode == "lines":
        files = collections.defaultdict(list)
        for f, n in pairs:
            files[f].append(n)
        fl = sorted(files)
    else:
        fl = sorted(p for p in paths if p.endswith((".c", ".h")))
    q = "".join(f"{r}:{f}\n" for r in revs for f in fl).encode()
    out = git(gd, "cat-file", "--batch-check=%(objectname) %(objecttype)", inp=q).decode().split("\n")
    oids = [o.split()[0] if o.endswith(" blob") else None for o in out[:len(revs) * len(fl)]]
    blobs, val = Blobs(gd), {}
    for i, oid in enumerate(oids):
        f = fl[i % len(fl)]
        if not oid or (oid, f) in val:
            continue
        text = blobs.read(oid)
        if mode == "lines":
            L = text.split("\n")
            val[(oid, f)] = sum(1 for n in files[f]
                                if n <= len(L) and any("Alloc" in L[k] for k in range(max(0, n - 4), n)))
        else:
            val[(oid, f)] = sum(1 << j for j, s in enumerate(lits) if s in text)
    res = []
    for ri, r in enumerate(revs):
        row = [val.get((oids[ri * len(fl) + j], fl[j])) for j in range(len(fl))]
        if mode == "lines":
            s = sum(v for v in row if v)
        else:
            acc = 0
            for v in row:
                if v:
                    acc |= v
            s = bin(acc).count("1")
        res.append((s, r))
    res.sort(key=lambda x: (-x[0], x[1]))
    return res, len(revs)


def main():
    args, opt, av = [], {}, sys.argv[1:]
    while av:
        a = av.pop(0)
        if a in ("--mode", "--top") and av:
            opt[a] = av.pop(0)
        else:
            args.append(a)
    if len(args) != 2 or opt.get("--mode", "lines") not in ("lines", "strings"):
        sys.exit(__doc__)
    ko, gd = args
    mode, top = opt.get("--mode"), int(opt.get("--top", 8))
    strs, paths = module_strings(ko), repo_paths(gd)
    pairs = line_pairs(strs, paths)
    lits = literal_set(strs)
    mode = mode or ("lines" if pairs else "strings")
    res, n = score(gd, mode, pairs, lits, paths)
    total = len({(f.split("/")[-1], n) for f, n in pairs}) if mode == "lines" else len(lits)
    print(f"mode {mode}: {total} fingerprints, {n} commits")
    for s, r in res[:top]:
        info = git(gd, "log", "-1", "--format=%cs %s", r).decode().strip()[:70]
        br = git(gd, "branch", "--contains", r, "--format=%(refname:short)").decode().split()
        print(f"{s:5d} {r[:12]} {info} | {len(br)} branches {br[:2]}")


if __name__ == "__main__":
    main()
