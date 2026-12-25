#!/usr/bin/env python3
"""debian_toolroot.py: an amd64 Debian trixie "tool root" with mmdebstrap, apt, dpkg and arch-test for the Debian
root build (docs/debian.md), so the host needs neither apt nor dpkg nor the AUR.

  debian_toolroot.py build [DIR]      DIR default work/debian/toolroot
  debian_toolroot.py run DIR CMD...   run CMD inside it (user namespace with the subuid range, own mount ns)

Trust chain: InRelease verified by gpgv against the Debian archive key (keyring taken from the verified
debian-archive-keyring .deb after the first run; the first run uses DEBIAN_KEYRING or Arch's
/usr/share/keyrings/debian-archive-keyring.gpg) -> SHA256 of main/binary-{amd64,all}/Packages.xz from InRelease ->
SHA256 of every .deb from Packages. Dependencies: Pre-Depends + Depends, first alternative that exists (real or
Provides), versions ignored (one suite). Unpacking: ar + tar (data.tar.*), no maintainer scripts; afterwards the
merged-/usr links, /etc/passwd basics and dpkg's status file (so apt inside knows what is installed) are written.
Host needs: python3, gpgv (gnupg), ar (binutils), tar, xz, zstd, unshare/newuidmap (util-linux, shadow), and
qemu-user-static-binfmt for the arm64 target build."""
import hashlib
import lzma
import os
import shutil
import subprocess
import sys
import tempfile
import urllib.request

MIRROR = os.environ.get("DEBIAN_MIRROR", "https://deb.debian.org/debian")
SUITE = "trixie"
SEEDS = ["mmdebstrap", "apt", "dpkg", "arch-test", "debian-archive-keyring", "perl", "gpgv", "sqv", "tar", "xz-utils",
         "zstd", "gzip", "bzip2", "coreutils", "bash", "dash", "grep", "sed", "findutils", "diffutils", "util-linux",
         "mount", "ca-certificates", "libdpkg-perl", "base-files", "base-passwd", "debianutils", "hostname",
         "ncurses-base", "sensible-utils", "init-system-helpers", "libc-bin", "uidmap", "fakeroot"]
REPO = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..")
HOST_KEYRING = os.environ.get("DEBIAN_KEYRING", "/usr/share/keyrings/debian-archive-keyring.gpg")


def fetch(url, dest):
    with urllib.request.urlopen(url, timeout=60) as r, open(dest, "wb") as f:
        shutil.copyfileobj(r, f)


def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for b in iter(lambda: f.read(1 << 20), b""):
            h.update(b)
    return h.hexdigest()


def inrelease_hashes(text):
    """{path: sha256} from the SHA256 section of an InRelease file"""
    out, sec = {}, False
    for line in text.splitlines():
        if line.startswith("SHA256:"):
            sec = True
            continue
        if sec and line.startswith(" "):
            h, _, p = line.split()
            out[p] = h
        elif sec:
            sec = False
    return out


def parse_packages(text):
    """{name: fields} (first stanza per name wins) and {virtual: [providers]}"""
    pkgs, prov = {}, {}
    for st in text.split("\n\n"):
        f, last = {}, None
        for line in st.splitlines():
            if line.startswith(" ") and last:
                f[last] += "\n" + line
            elif ":" in line:
                last, _, v = line.partition(":")
                f[last] = v.strip()
        if "Package" not in f or f["Package"] in pkgs:
            continue
        pkgs[f["Package"]] = f
        for p in f.get("Provides", "").split(","):
            p = p.split("(")[0].strip()
            if p:
                prov.setdefault(p, []).append(f["Package"])
    return pkgs, prov


def deps(fields):
    """[[alternatives]] of Pre-Depends + Depends, names only (arch qualifiers and versions dropped)"""
    out = []
    for key in ("Pre-Depends", "Depends"):
        for group in fields.get(key, "").split(","):
            alts = [a.split("(")[0].split(":")[0].strip() for a in group.split("|")]
            alts = [a for a in alts if a]
            if alts:
                out.append(alts)
    return out


def resolve(seeds, pkgs, prov):
    """closure over the dependencies; first alternative that is a real package, else its first provider"""
    want, seen = list(seeds), set()
    while want:
        n = want.pop()
        if n in seen:
            continue
        if n not in pkgs:
            if n in prov:
                n = prov[n][0]
                if n in seen:
                    continue
            else:
                raise SystemExit("unresolvable: %s" % n)
        seen.add(n)
        for alts in deps(pkgs[n]):
            pick = next((a for a in alts if a in pkgs or a in prov), None)
            if pick is None:
                raise SystemExit("%s: no alternative of %s" % (n, alts))
            if pick in prov and pick not in pkgs and any(p in seen for p in prov[pick]):
                continue
            want.append(pick)
    return sorted(seen)


def signature_ok(status):
    """gpgv status lines -> accept? As apt: at least one valid signature by a key of the keyring, no bad one.
    Debian signs with several keys; an older keyring (Ubuntu 24.04) lacks some of them (NO_PUBKEY), for which
    gpgv's exit code alone reports a failure. Expired or revoked keys do not count (EXPKEYSIG, REVKEYSIG)."""
    kinds = [l.split()[1] for l in status.splitlines() if l.startswith("[GNUPG:] ") and len(l.split()) > 1]
    return "GOODSIG" in kinds and "VALIDSIG" in kinds and "BADSIG" not in kinds


def verified_index(work, keyring):
    ir = os.path.join(work, "InRelease")
    fetch("%s/dists/%s/InRelease" % (MIRROR, SUITE), ir)
    r = subprocess.run(["gpgv", "--status-fd", "1", "--keyring", keyring, ir], capture_output=True, text=True)
    if not signature_ok(r.stdout):
        raise SystemExit("InRelease: signature check failed\n" + r.stderr)
    hashes = inrelease_hashes(open(ir, encoding="utf-8").read())
    text = ""
    for arch in ("amd64", "all"):
        p = "main/binary-%s/Packages.xz" % arch
        dst = os.path.join(work, "Packages-%s.xz" % arch)
        fetch("%s/dists/%s/%s" % (MIRROR, SUITE, p), dst)
        if sha256(dst) != hashes.get(p):
            raise SystemExit("%s: hash mismatch" % p)
        text += lzma.open(dst, "rt", encoding="utf-8").read() + "\n\n"
    return parse_packages(text)


def unpack(deb, root, work):
    d = tempfile.mkdtemp(dir=work)
    subprocess.run(["ar", "x", os.path.abspath(deb)], cwd=d, check=True)
    data = [f for f in os.listdir(d) if f.startswith("data.tar")]
    if len(data) != 1:
        raise SystemExit("%s: no data.tar" % deb)
    subprocess.run(["tar", "-xf", os.path.join(d, data[0]), "-C", root, "--no-same-owner", "--keep-directory-symlink"],
                   check=True)
    shutil.rmtree(d)


def finish(root, names, pkgs):
    for d in ("bin", "sbin", "lib", "lib64"):          # merged /usr
        p = os.path.join(root, d)
        if not os.path.lexists(p):
            os.symlink("usr/" + d, p)
    for d in ("proc", "sys", "dev", "tmp", "run", "work", "var/lib/dpkg/updates", "var/lib/dpkg/info", "etc/apt"):
        os.makedirs(os.path.join(root, d), exist_ok=True)
    os.chmod(os.path.join(root, "tmp"), 0o1777)
    for f, text in (("etc/passwd", "root:x:0:0:root:/root:/bin/bash\n_apt:x:42:65534::/nonexistent:/usr/sbin/nologin\n"),
                    ("etc/group", "root:x:0:\nnogroup:x:65534:\n"), ("etc/hostname", "b6-toolroot\n"),
                    ("var/lib/dpkg/available", ""), ("etc/resolv.conf", "")):
        with open(os.path.join(root, f), "w") as fh:
            fh.write(text)
    with open(os.path.join(root, "var/lib/dpkg/status"), "w") as fh:
        for n in names:
            f = pkgs[n]
            fh.write("Package: %s\nStatus: install ok installed\nVersion: %s\nArchitecture: %s\n\n"
                     % (n, f["Version"], f["Architecture"]))
    shutil.copy("/etc/resolv.conf", os.path.join(root, "etc/resolv.conf"))


def build(root):
    root = os.path.abspath(root)
    work = os.path.join(os.path.dirname(root), "toolroot-cache")
    os.makedirs(work, exist_ok=True)
    own = os.path.join(work, "debian-archive-keyring.gpg")
    keyring = own if os.path.exists(own) else HOST_KEYRING
    pkgs, prov = verified_index(work, keyring)
    names = resolve(SEEDS, pkgs, prov)
    if os.path.exists(root):
        shutil.rmtree(root)
    os.makedirs(root)
    for n in names:
        f = pkgs[n]
        deb = os.path.join(work, os.path.basename(f["Filename"]))
        if not (os.path.exists(deb) and sha256(deb) == f["SHA256"]):
            fetch("%s/%s" % (MIRROR, f["Filename"]), deb)
            if sha256(deb) != f["SHA256"]:
                raise SystemExit("%s: hash mismatch" % deb)
        unpack(deb, root, work)
    finish(root, names, pkgs)
    kr = os.path.join(root, "usr/share/keyrings/debian-archive-keyring.gpg")
    shutil.copy(kr, own)                                    # verified keyring for later runs
    print("toolroot: %d packages in %s" % (len(names), root))


def run(root, cmd):
    """unshare: user ns (subuid range, root inside), mount + pid ns; /proc, /dev, the repo's work/ bound in at
    /work, the whole repo read-only at /repo (sources for builds in an SDK root, qt/sdk.sh)"""
    root = os.path.abspath(root)
    work = os.path.abspath(os.path.join(REPO, "work"))
    inner = ('set -e; R="$1"; shift; mkdir -p "$R/work" "$R/repo"; mount --rbind /dev "$R/dev"; '
             'mount -t proc proc "$R/proc"; mount --rbind /sys "$R/sys"; mount --bind "%s" "$R/work"; '
             'mount --bind "%s" "$R/repo"; mount -o remount,bind,ro "$R/repo"; '
             'exec chroot "$R" /usr/bin/env -i PATH=/usr/sbin:/usr/bin HOME=/root TMPDIR=/tmp "$@"'
             % (work, os.path.abspath(REPO)))
    return subprocess.run(["unshare", "--map-auto", "--map-root-user", "--mount", "--pid", "--fork", "sh", "-c",
                           inner, "sh", root] + cmd).returncode


def main():
    a = sys.argv[1:]
    if a[:1] == ["build"]:
        build(a[1] if len(a) > 1 else os.path.join(REPO, "work/debian/toolroot"))
    elif a[:1] == ["run"] and len(a) > 2:
        sys.exit(run(a[1], a[2:]))
    else:
        sys.exit(__doc__)


if __name__ == "__main__":
    main()
