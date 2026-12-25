#!/usr/bin/env python3
"""Build a flat-pool APT archive from .deb files, with the Python standard library only.

  aptrepo.py build OUTDIR DEB... [--suite stable] [--component main] [--origin NAME] [--label NAME]
      OUTDIR/pool/main/<name>_<version>_<arch>.deb
      OUTDIR/dists/<suite>/main/binary-arm64/Packages(.gz)   (Architecture all listed too)
      OUTDIR/dists/<suite>/Release                             unsigned; sign it with:
  aptrepo.py sign OUTDIR [--suite stable] --key KEYID          gpg --clearsign -> InRelease, detached -> Release.gpg
  aptrepo.py fields DEB                                        the control fields of a package

Debs already in OUTDIR/pool are kept and indexed too (older versions stay installable); the same file name with
different content is refused (a published version never changes). Date: SOURCE_DATE_EPOCH or now.
The reader's source line: "deb [signed-by=/usr/share/keyrings/b6.gpg] URL stable main".
Test: tools/tests/test_aptrepo.py.
"""
import argparse
import email.utils
import gzip
import hashlib
import io
import os
import shutil
import subprocess
import sys
import tarfile
import time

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


def build(a):
    pool = os.path.join(a.outdir, "pool", a.component)
    os.makedirs(pool, exist_ok=True)
    for d in a.debs:
        ctl = fields(d)
        name = "%s_%s_%s.deb" % (field(ctl, "Package"), field(ctl, "Version"), field(ctl, "Architecture"))
        dst = os.path.join(pool, name)
        if os.path.exists(dst):
            if open(dst, "rb").read() != open(d, "rb").read():
                sys.exit("aptrepo: %s is already published with other content: raise the version" % name)
            continue
        shutil.copyfile(d, dst)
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
    for p in (b, s):
        p.add_argument("--suite", default="stable")
    b.add_argument("--component", default="main")
    b.add_argument("--origin", default="bigme-b6-linux")
    b.add_argument("--label", default="bigme-b6-linux")
    f = sub.add_parser("fields")
    f.add_argument("deb")
    a = ap.parse_args()
    if a.cmd == "build":
        build(a)
    elif a.cmd == "sign":
        sign(a)
    else:
        print(fields(a.deb))


if __name__ == "__main__":
    main()
