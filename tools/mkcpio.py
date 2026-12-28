#!/usr/bin/env python3
"""Build a gzip'd newc cpio initramfs from a directory, without root.

All entries are owned by root:root. Device nodes that cannot be created
as a normal user are added with --dev.

Usage:
  mkcpio.py rootdir/ -o initramfs.cpio.gz --dev /dev/console:c:5:1:600 --dev /dev/null:c:1:3:666
"""
import argparse
import gzip
import os
import stat
import sys


class Writer:
    def __init__(self, f):
        self.f, self.ino = f, 1

    def entry(self, name, mode, data=b"", rdev=(0, 0), nlink=1):
        name_b = name.encode() + b"\0"
        hdr = "070701" + "".join(f"{v:08X}" for v in (
            self.ino, mode, 0, 0, nlink, 0, len(data), 0, 0, rdev[0], rdev[1], len(name_b), 0))
        self.ino += 1
        self.f.write(hdr.encode() + name_b)
        self.f.write(b"\0" * ((4 - (110 + len(name_b)) % 4) % 4))
        self.f.write(data)
        self.f.write(b"\0" * ((4 - len(data) % 4) % 4))


def build(root, out, devs):
    # no time and no file name in the header: the same tree gives the same bytes (tools/pkgsame.py)
    with open(out, "wb") as raw, gzip.GzipFile("", "wb", compresslevel=9, fileobj=raw, mtime=0) as gz:
        w = Writer(gz)
        seen = set()
        for dirpath, dirnames, filenames in os.walk(root):
            dirnames.sort()
            for n in sorted(dirnames) + sorted(filenames):
                full = os.path.join(dirpath, n)
                rel = os.path.relpath(full, root)
                st = os.lstat(full)
                perm = stat.S_IMODE(st.st_mode)
                if stat.S_ISLNK(st.st_mode):
                    w.entry(rel, stat.S_IFLNK | 0o777, os.readlink(full).encode())
                elif stat.S_ISDIR(st.st_mode):
                    w.entry(rel, stat.S_IFDIR | perm, nlink=2)
                elif stat.S_ISREG(st.st_mode):
                    with open(full, "rb") as fh:
                        w.entry(rel, stat.S_IFREG | perm, fh.read())
                else:
                    sys.exit(f"unsupported file type: {rel}")
                seen.add(rel)
        for spec in devs:
            path, kind, major, minor, perm = spec.split(":")
            rel = path.lstrip("/")
            parent = os.path.dirname(rel)
            if parent and parent not in seen:
                w.entry(parent, stat.S_IFDIR | 0o755, nlink=2)
                seen.add(parent)
            mode = (stat.S_IFCHR if kind == "c" else stat.S_IFBLK) | int(perm, 8)
            w.entry(rel, mode, rdev=(int(major), int(minor)))
        w.entry("TRAILER!!!", 0)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("root")
    ap.add_argument("-o", "--output", required=True)
    ap.add_argument("--dev", action="append", default=[], help="path:c|b:major:minor:octal-perm")
    a = ap.parse_args()
    build(a.root, a.output, a.dev)
    print(f"{a.output}: {os.path.getsize(a.output)} bytes")


if __name__ == "__main__":
    main()
