#!/usr/bin/env python3
"""Build a Debian binary package (.deb) from a staged tree, with the Python standard library only.

  mkdeb.py ROOT -o OUT.deb --name NAME --version VERSION --arch arm64|all --description "Short\\nlong ..."
           [--depends "a, b (>= 1)"] [--recommends ...] [--section misc] [--maintainer "Name <mail>"]
           [--conffile /etc/x.conf ...] [--script postinst=FILE ...] [--field "Key: value" ...]

ROOT holds the package's files with their final paths (ROOT/usr/..., ROOT/etc/...). All files are owned by root;
modes are kept (0755 for anything executable, else 0644; directories 0755). The output is reproducible: sorted
members, one time stamp (SOURCE_DATE_EPOCH, default 0). control.tar.xz carries control, md5sums, conffiles and
the maintainer scripts (preinst, postinst, prerm, postrm).
Test: tools/tests/test_mkdeb.py (structure; dpkg-deb in the Debian tool root when it exists).
"""
import argparse
import hashlib
import io
import os
import re
import sys
import tarfile

SCRIPTS = ("preinst", "postinst", "prerm", "postrm")


def tar_add(tf, name, mtime, data=None, mode=0o644, link=None, isdir=False):
    ti = tarfile.TarInfo(name)
    ti.mtime = mtime
    ti.uid = ti.gid = 0
    ti.uname = ti.gname = "root"
    if isdir:
        ti.type, ti.mode = tarfile.DIRTYPE, 0o755
        tf.addfile(ti)
    elif link is not None:
        ti.type, ti.mode, ti.linkname = tarfile.SYMTYPE, 0o777, link
        tf.addfile(ti)
    else:
        ti.mode, ti.size = mode, len(data)
        tf.addfile(ti, io.BytesIO(data))


def data_tar(root, mtime):
    buf = io.BytesIO()
    md5, size = [], 0
    with tarfile.open(fileobj=buf, mode="w:xz", format=tarfile.GNU_FORMAT, preset=6) as tf:
        tar_add(tf, "./", mtime, isdir=True)
        for dp, dns, fns in os.walk(root):
            dns.sort()
            rel = os.path.relpath(dp, root)
            if rel != ".":
                tar_add(tf, "./" + rel + "/", mtime, isdir=True)
            for d in list(dns):                      # symlinks to directories are entries, not walked
                p = os.path.join(dp, d)
                if os.path.islink(p):
                    tar_add(tf, "./" + os.path.relpath(p, root), mtime, link=os.readlink(p))
                    dns.remove(d)
            for f in sorted(fns):
                p = os.path.join(dp, f)
                name = os.path.relpath(p, root)
                if os.path.islink(p):
                    tar_add(tf, "./" + name, mtime, link=os.readlink(p))
                    continue
                if not os.path.isfile(p):
                    sys.exit("mkdeb: not a regular file: %s" % p)
                data = open(p, "rb").read()
                tar_add(tf, "./" + name, mtime, data, 0o755 if os.stat(p).st_mode & 0o111 else 0o644)
                md5.append("%s  %s\n" % (hashlib.md5(data).hexdigest(), name))
                size += len(data)
    return buf.getvalue(), "".join(md5), size


def control_text(a, installed_kb):
    for v, what, pat in ((a.name, "name", r"[a-z0-9][a-z0-9+.-]+"), (a.version, "version", r"[0-9][A-Za-z0-9.+~-]*"),
                         (a.arch, "architecture", r"arm64|all|amd64")):
        if not re.fullmatch(pat, v):
            sys.exit("mkdeb: bad %s: %r" % (what, v))
    lines = a.description.replace("\\n", "\n").split("\n")
    if not lines[0].strip():
        sys.exit("mkdeb: empty description")
    f = [("Package", a.name), ("Version", a.version), ("Architecture", a.arch), ("Maintainer", a.maintainer),
         ("Installed-Size", str(installed_kb)), ("Depends", a.depends), ("Recommends", a.recommends),
         ("Section", a.section), ("Priority", "optional")]
    out = "".join("%s: %s\n" % (k, v) for k, v in f if v)
    for x in a.field:
        if not re.fullmatch(r"[A-Za-z][A-Za-z0-9-]*: \S.*", x):
            sys.exit("mkdeb: bad --field: %r" % x)
        out += x + "\n"
    out += "Description: %s\n" % lines[0].strip()
    for l in lines[1:]:
        out += " %s\n" % (l.strip() or ".")
    return out


def ar_member(name, data, mtime):
    h = "%-16s%-12d%-6d%-6d%-8s%-10d`\n" % (name, mtime, 0, 0, "100644", len(data))
    return h.encode() + data + (b"\n" if len(data) % 2 else b"")


def build(a):
    mtime = int(os.environ.get("SOURCE_DATE_EPOCH", "0"))
    data, md5, size = data_tar(a.root, mtime)
    for c in a.conffile:
        if not c.startswith("/") or not os.path.isfile(os.path.join(a.root, c[1:])):
            sys.exit("mkdeb: conffile not in the package: %s" % c)
    cbuf = io.BytesIO()
    with tarfile.open(fileobj=cbuf, mode="w:xz", format=tarfile.GNU_FORMAT) as tf:
        tar_add(tf, "./", mtime, isdir=True)
        tar_add(tf, "./control", mtime, control_text(a, (size + 1023) // 1024).encode())
        tar_add(tf, "./md5sums", mtime, md5.encode())
        if a.conffile:
            tar_add(tf, "./conffiles", mtime, "".join(c + "\n" for c in sorted(a.conffile)).encode())
        for s in a.script:
            k, _, path = s.partition("=")
            if k not in SCRIPTS or not os.path.isfile(path):
                sys.exit("mkdeb: bad --script: %s" % s)
            tar_add(tf, "./" + k, mtime, open(path, "rb").read(), 0o755)
    deb = b"!<arch>\n" + ar_member("debian-binary", b"2.0\n", mtime) + \
        ar_member("control.tar.xz", cbuf.getvalue(), mtime) + ar_member("data.tar.xz", data, mtime)
    with open(a.output, "wb") as f:
        f.write(deb)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("root")
    ap.add_argument("-o", "--output", required=True)
    ap.add_argument("--name", required=True)
    ap.add_argument("--version", required=True)
    ap.add_argument("--arch", required=True)
    ap.add_argument("--description", required=True)
    ap.add_argument("--depends", default="")
    ap.add_argument("--recommends", default="")
    ap.add_argument("--section", default="misc")
    ap.add_argument("--maintainer", default="bigme-b6-linux <noreply@invalid>")
    ap.add_argument("--conffile", action="append", default=[])
    ap.add_argument("--script", action="append", default=[])
    ap.add_argument("--field", action="append", default=[])
    a = ap.parse_args()
    if not os.path.isdir(a.root):
        sys.exit("mkdeb: no such directory: %s" % a.root)
    build(a)


if __name__ == "__main__":
    main()
