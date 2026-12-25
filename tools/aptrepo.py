#!/usr/bin/env python3
"""Build a flat-pool APT archive from .deb files, with the Python standard library only.

  aptrepo.py build OUTDIR DEB... [--suite stable] [--component main] [--origin NAME] [--label NAME] [--keep N]
      OUTDIR/pool/main/<name>_<version>_<arch>.deb
      OUTDIR/dists/<suite>/main/binary-arm64/Packages(.gz)   (Architecture all listed too)
      OUTDIR/dists/<suite>/Release                             unsigned; sign it with:
  aptrepo.py sign OUTDIR [--suite stable] --key KEYID          gpg --clearsign -> InRelease, detached -> Release.gpg
  aptrepo.py pull URL OUTDIR [--suite stable]                 fetch the packages of a published archive into
      OUTDIR/pool (each checked against the SHA-256 of its index; no archive at URL yet = nothing to do), so
      that a new "build" keeps them
  aptrepo.py fields DEB                                        the control fields of a package
  aptrepo.py vercmp A B                                        compare two Debian versions: prints -1, 0 or 1

Debs already in OUTDIR/pool are kept and indexed too (older versions stay installable). A published version
never changes: a .deb whose file name is already in the pool is left out with a note (--strict: an error when
its content differs). --keep N removes all but the N highest versions of every package from the pool.
Date: SOURCE_DATE_EPOCH or now.
The reader's source line: "deb [signed-by=/usr/share/keyrings/b6.gpg] URL stable main".
Test: tools/tests/test_aptrepo.py.
"""
import argparse
import email.utils
import functools
import gzip
import hashlib
import io
import os
import shutil
import re
import subprocess
import sys
import tarfile
import time
import urllib.error
import urllib.request

ARCH = "arm64"


def ar_members(data):
    if data[:8] != b"!<arch>\n":
        sys.exit("aptrepo: not a .deb (no ar magic)")
    o, out = 8, {}
    while o + 60 <= len(data):
        name = data[o:o + 16].decode().strip().rstrip("/")
        size = int(data[o + 48:o + 58])
        out[name] = data[o + 60:o + 60 + size]
        o += 60 + size + size % 2
    return out


def fields(path):
    m = ar_members(open(path, "rb").read())
    c = next((v for k, v in m.items() if k.startswith("control.tar")), None)
    if c is None:
        sys.exit("aptrepo: no control archive in %s" % path)
    with tarfile.open(fileobj=io.BytesIO(c)) as tf:
        text = tf.extractfile(next(x for x in tf.getmembers() if x.name.lstrip("./") == "control")).read().decode()
    return text.strip("\n")


def field(text, key):
    for l in text.split("\n"):
        if l.startswith(key + ": "):
            return l[len(key) + 2:]
    return ""


def _order(c):
    return -1 if c == "~" else ord(c) if c.isalpha() else ord(c) + 256


def _verrevcmp(a, b):
    """dpkg's comparison of an upstream version or revision string."""
    i = j = 0
    while i < len(a) or j < len(b):
        while (i < len(a) and not a[i].isdigit()) or (j < len(b) and not b[j].isdigit()):
            ac = _order(a[i]) if i < len(a) and not a[i].isdigit() else 0
            bc = _order(b[j]) if j < len(b) and not b[j].isdigit() else 0
            if ac != bc:
                return -1 if ac < bc else 1
            i += 1
            j += 1
        x = y = i
        while y < len(a) and a[y].isdigit():
            y += 1
        u = v = j
        while v < len(b) and b[v].isdigit():
            v += 1
        na, nb = int(a[x:y] or 0), int(b[u:v] or 0)
        if na != nb:
            return -1 if na < nb else 1
        i, j = y, v
    return 0


def vercmp(a, b):
    def parts(v):
        epoch, _, rest = v.rpartition(":") if ":" in v else ("0", "", v)
        up, _, rev = rest.rpartition("-") if "-" in rest else (rest, "", "")
        return int(epoch or 0), up, rev
    (ea, ua, ra), (eb, ub, rb) = parts(a), parts(b)
    if ea != eb:
        return -1 if ea < eb else 1
    return _verrevcmp(ua, ub) or _verrevcmp(ra, rb)


def pull(a):
    base = a.url.rstrip("/")
    try:
        with urllib.request.urlopen("%s/dists/%s/main/binary-%s/Packages" % (base, a.suite, ARCH), timeout=60) as r:
            index = r.read().decode()
    except (urllib.error.HTTPError, FileNotFoundError, urllib.error.URLError) as e:
        if isinstance(e, urllib.error.HTTPError) and e.code != 404:
            sys.exit("aptrepo: %s: %s" % (base, e))
        if isinstance(e, urllib.error.URLError) and not isinstance(e, urllib.error.HTTPError) \
                and not isinstance(e.reason, FileNotFoundError):
            sys.exit("aptrepo: %s: %s" % (base, e))
        print("aptrepo: no archive at %s yet" % base)
        return
    n = 0
    for st in index.split("\n\n"):
        name, want = field(st, "Filename"), field(st, "SHA256")
        if not name:
            continue
        if not re.fullmatch(r"pool/[a-z]+/[A-Za-z0-9.+~_-]+\.deb", name) or not re.fullmatch(r"[0-9a-f]{64}", want):
            sys.exit("aptrepo: bad index entry: %r" % name)
        dst = os.path.join(a.outdir, name)
        if not (os.path.exists(dst) and hashlib.sha256(open(dst, "rb").read()).hexdigest() == want):
            with urllib.request.urlopen("%s/%s" % (base, urllib.request.quote(name)), timeout=300) as r:
                data = r.read()
            if hashlib.sha256(data).hexdigest() != want:
                sys.exit("aptrepo: %s: SHA-256 differs from the index" % name)
            os.makedirs(os.path.dirname(dst), exist_ok=True)
            with open(dst, "wb") as f:
                f.write(data)
        n += 1
    print("aptrepo: %d published package(s) from %s" % (n, base))


def build(a):
    pool = os.path.join(a.outdir, "pool", a.component)
    os.makedirs(pool, exist_ok=True)
    for d in a.debs:
        ctl = fields(d)
        name = "%s_%s_%s.deb" % (field(ctl, "Package"), field(ctl, "Version"), field(ctl, "Architecture"))
        dst = os.path.join(pool, name)
        if os.path.exists(dst):
            if open(dst, "rb").read() != open(d, "rb").read():
                if a.strict:
                    sys.exit("aptrepo: %s is already published with other content: raise the version" % name)
                print("aptrepo: %s is already published: the published file stays" % name)
            continue
        shutil.copyfile(d, dst)
    if a.keep > 0:
        byname = {}
        for f in os.listdir(pool):
            if f.endswith(".deb"):
                ctl = fields(os.path.join(pool, f))
                byname.setdefault((field(ctl, "Package"), field(ctl, "Architecture")), []).append(
                    (field(ctl, "Version"), f))
        for vs in byname.values():
            vs.sort(key=functools.cmp_to_key(lambda x, y: vercmp(x[0], y[0])), reverse=True)
            for _, f in vs[a.keep:]:
                os.remove(os.path.join(pool, f))
    stanzas = []
    for f in sorted(os.listdir(pool)):
        if not f.endswith(".deb"):
            continue
        p = os.path.join(pool, f)
        data = open(p, "rb").read()
        ctl = fields(p)
        if field(ctl, "Architecture") not in (ARCH, "all"):
            continue
        head, _, desc = ctl.partition("\nDescription: ")
        stanzas.append("%s\nFilename: pool/%s/%s\nSize: %d\nMD5sum: %s\nSHA256: %s\nDescription: %s\n" % (
            head, a.component, f, len(data), hashlib.md5(data).hexdigest(), hashlib.sha256(data).hexdigest(), desc))
    packages = "\n".join(stanzas).encode()
    rel_dir = os.path.join(a.outdir, "dists", a.suite)
    bin_dir = os.path.join(rel_dir, a.component, "binary-" + ARCH)
    os.makedirs(bin_dir, exist_ok=True)
    when = int(os.environ.get("SOURCE_DATE_EPOCH", time.time()))
    files = {"Packages": packages, "Packages.gz": gzip.compress(packages, mtime=when)}
    for n, d in files.items():
        with open(os.path.join(bin_dir, n), "wb") as f:
            f.write(d)
    rel = "Origin: %s\nLabel: %s\nSuite: %s\nCodename: %s\nDate: %s\nArchitectures: %s\nComponents: %s\n" % (
        a.origin, a.label, a.suite, a.suite, email.utils.formatdate(when, usegmt=True), ARCH, a.component)
    for algo in ("MD5Sum", "SHA256"):
        rel += algo + ":\n"
        for n in sorted(files):
            h = hashlib.new("md5" if algo == "MD5Sum" else "sha256", files[n]).hexdigest()
            rel += " %s %d %s/binary-%s/%s\n" % (h, len(files[n]), a.component, ARCH, n)
    with open(os.path.join(rel_dir, "Release"), "w") as f:
        f.write(rel)
    for n in ("InRelease", "Release.gpg"):                 # signatures of the old index
        if os.path.exists(os.path.join(rel_dir, n)):
            os.remove(os.path.join(rel_dir, n))
    print("aptrepo: %d package(s) in %s" % (len(stanzas), a.outdir))


def sign(a):
    rel_dir = os.path.join(a.outdir, "dists", a.suite)
    rel = os.path.join(rel_dir, "Release")
    base = ["gpg", "--batch", "--yes", "--local-user", a.key]
    for args in (["--clearsign", "-o", os.path.join(rel_dir, "InRelease"), rel],
                 ["--armor", "--detach-sign", "-o", os.path.join(rel_dir, "Release.gpg"), rel]):
        r = subprocess.run(base + args)
        if r.returncode:
            sys.exit("aptrepo: gpg failed")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    b = sub.add_parser("build")
    b.add_argument("outdir")
    b.add_argument("debs", nargs="*")
    s = sub.add_parser("sign")
    s.add_argument("outdir")
    s.add_argument("--key", required=True)
    pl = sub.add_parser("pull")
    pl.add_argument("url")
    pl.add_argument("outdir")
    for p in (b, s, pl):
        p.add_argument("--suite", default="stable")
    b.add_argument("--keep", type=int, default=0)
    b.add_argument("--strict", action="store_true")
    b.add_argument("--component", default="main")
    b.add_argument("--origin", default="bigme-b6-linux")
    b.add_argument("--label", default="bigme-b6-linux")
    f = sub.add_parser("fields")
    f.add_argument("deb")
    vc = sub.add_parser("vercmp")
    vc.add_argument("a")
    vc.add_argument("b")
    a = ap.parse_args()
    if a.cmd == "build":
        build(a)
    elif a.cmd == "sign":
        sign(a)
    elif a.cmd == "pull":
        pull(a)
    elif a.cmd == "vercmp":
        print(vercmp(a.a, a.b))
    else:
        print(fields(a.deb))


if __name__ == "__main__":
    main()
