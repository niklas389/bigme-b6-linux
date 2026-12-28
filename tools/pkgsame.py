#!/usr/bin/env python3
"""Is a freshly built package the same as the one already published? Then the published one is used again, and a
reader does not download and install it once more (debian/pkg.sh with B6_PREV).

  pkgsame.py NEW.deb PREVDIR

PREVDIR is searched (recursively) for the highest version of the same package and architecture. Same content: prints
its path, exit status 0. Otherwise prints what differs to stderr, exit status 1. Compared: every file (content, mode,
owner, link target), the maintainer scripts, the conffile list and the control fields. Not compared, because they
change with every build and mean nothing by themselves:
  - the version, and the versions in ">=" dependencies on our own packages (b6-*). An exact one ("=", up to
    1.2.1) counts: kept, that package would hold back the packages it names,
  - file times,
  - the AVB data behind a boot image (random salt, throwaway key per build; its properties are constants of
    tools/boot_template.py).
Test: tools/tests/test_pkgsame.py.
"""
import hashlib
import io
import os
import re
import struct
import sys
import tarfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import aptrepo  # noqa: E402


def payload(data):
    """a boot image with an AVB footer: the image itself, else everything"""
    if data[:8] == b"ANDROID!" and data[-64:-60] == b"AVBf":
        size = struct.unpack(">Q", data[-52:-44])[0]
        if 0 < size < len(data):
            return data[:size]
    return data


def tar_items(members, prefix):
    raw = next((v for k, v in members.items() if k.startswith(prefix)), None)
    if raw is None:
        sys.exit("pkgsame: no %s in the package" % prefix)
    out = {}
    with tarfile.open(fileobj=io.BytesIO(raw)) as tf:
        for m in tf.getmembers():
            digest = hashlib.sha256(payload(tf.extractfile(m).read())).hexdigest() if m.isreg() else ""
            out[m.name] = (m.type, m.mode, m.uid, m.gid, m.linkname, digest)
    return out


def summary(path):
    with open(path, "rb") as f:
        members = aptrepo.ar_members(f.read())
    ctl = tar_items(members, "control.tar")
    for k in ("./control", "./md5sums"):                  # the fields below; the sums follow from the files
        ctl.pop(k, None)
    fields = []
    for line in aptrepo.fields(path).split("\n"):
        if line.startswith("Version:"):
            continue
        if line.startswith(("Depends:", "Pre-Depends:", "Recommends:")):
            line = re.sub(r"\b(b6-[a-z0-9-]+) \(>= [^)]*\)", r"\1", line)
        fields.append(line)
    return {"control": sorted(fields), "scripts": ctl, "files": tar_items(members, "data.tar")}


def newest(prev, name, arch):
    best = None
    for dp, _, fns in os.walk(prev):
        for fn in fns:
            if not (fn.startswith(name + "_") and fn.endswith(".deb")):
                continue
            path = os.path.join(dp, fn)
            f = aptrepo.fields(path)
            if aptrepo.field(f, "Package") != name or aptrepo.field(f, "Architecture") != arch:
                continue
            v = aptrepo.field(f, "Version")
            if best is None or aptrepo.vercmp(v, best[0]) > 0:
                best = (v, path)
    return best[1] if best else None


def difference(a, b):
    """what differs, as short texts; empty = same"""
    out = [] if a["control"] == b["control"] else ["control fields"]
    for part in ("scripts", "files"):
        for k in sorted(set(a[part]) | set(b[part])):
            if a[part].get(k) != b[part].get(k):
                out.append(k[2:] if k.startswith("./") else k)
    return out


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    new, prev = sys.argv[1:]
    f = aptrepo.fields(new)
    name = aptrepo.field(f, "Package")
    old = newest(prev, name, aptrepo.field(f, "Architecture"))
    if old is None:
        print("%s: not published yet" % name, file=sys.stderr)
        return 1
    d = difference(summary(new), summary(old))
    if d:
        print("%s: changed since %s: %s%s" % (name, os.path.basename(old), ", ".join(d[:6]),
                                              " and %d more" % (len(d) - 6) if len(d) > 6 else ""), file=sys.stderr)
        return 1
    print(old)
    return 0


if __name__ == "__main__":
    sys.exit(main())
