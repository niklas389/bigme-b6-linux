#!/usr/bin/env python3
"""Self-test for tools/debian_toolroot.py: InRelease SHA256 section parsing, Packages parsing (continuation lines,
Provides), dependency fields (alternatives, versions, :any), the closure (virtual packages, alternatives, cycles,
unresolvable -> exit); static: gpgv before the Packages hashes are used, every .deb hash-checked before unpack,
no maintainer scripts run, unshare with the subuid range."""
import importlib.util
import os
import re

TOOL = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "debian_toolroot.py")
spec = importlib.util.spec_from_file_location("debian_toolroot", TOOL)
T = importlib.util.module_from_spec(spec)
spec.loader.exec_module(T)

INRELEASE = """-----BEGIN PGP SIGNED MESSAGE-----
Hash: SHA256

Origin: Debian
MD5Sum:
 0123 100 main/binary-amd64/Packages.xz
SHA256:
 aaaa 100 main/binary-amd64/Packages.xz
 bbbb 200 main/binary-all/Packages.xz
-----BEGIN PGP SIGNATURE-----
"""

PACKAGES = """Package: a
Version: 1
Architecture: amd64
Pre-Depends: libc6 (>= 2.36)
Depends: b | c, mta, perl:any
Description: x
 continued line

Package: b
Version: 2
Architecture: all
Depends: a

Package: c
Version: 3
Architecture: all

Package: postfix
Version: 4
Architecture: amd64
Provides: mta, mail-transport-agent (= 1)

Package: libc6
Version: 5
Architecture: amd64

Package: perl
Version: 6
Architecture: amd64

Package: a
Version: 0-older
Architecture: amd64
"""


def main():
    # signature rule as apt: one good signature is enough (an older keyring lacks the other keys), a bad one,
    # an expired key or no known key is not
    good, miss = "[GNUPG:] GOODSIG A x\n[GNUPG:] VALIDSIG B\n", "[GNUPG:] ERRSIG C\n[GNUPG:] NO_PUBKEY C\n"
    assert T.signature_ok(good) and T.signature_ok(good + miss) and T.signature_ok(miss + good)
    for bad in ("", miss, good + "[GNUPG:] BADSIG C x\n", "[GNUPG:] EXPKEYSIG A x\n[GNUPG:] VALIDSIG B\n"):
        assert not T.signature_ok(bad), bad
    h = T.inrelease_hashes(INRELEASE)
    assert h == {"main/binary-amd64/Packages.xz": "aaaa", "main/binary-all/Packages.xz": "bbbb"}, h
    pkgs, prov = T.parse_packages(PACKAGES)
    assert pkgs["a"]["Version"] == "1" and "continued line" in pkgs["a"]["Description"]
    assert prov == {"mta": ["postfix"], "mail-transport-agent": ["postfix"]}, prov
    assert T.deps(pkgs["a"]) == [["libc6"], ["b", "c"], ["mta"], ["perl"]], T.deps(pkgs["a"])
    assert T.resolve(["a"], pkgs, prov) == ["a", "b", "libc6", "perl", "postfix"]   # b first alt; cycle a<->b
    for bad in (["nothere"],):
        try:
            T.resolve(bad, pkgs, prov)
        except SystemExit:
            pass
        else:
            raise AssertionError("unresolvable accepted")
    assert set(T.SEEDS) >= {"mmdebstrap", "apt", "dpkg", "arch-test", "debian-archive-keyring", "gpgv"}

    src = open(TOOL).read()
    vi = src[src.index("def verified_index"):src.index("def unpack")]
    assert vi.index('"gpgv"') < vi.index("inrelease_hashes(") < vi.index("lzma.open")
    assert vi.index("sha256(dst) != hashes.get(p)") < vi.index("lzma.open")
    b = src[src.index("def build("):src.index("def run(")]
    assert b.index('sha256(deb) != f["SHA256"]') < b.index("unpack(deb")
    assert "postinst" not in src and "preinst" not in src and "control.tar" not in src
    assert re.search(r'"unshare", "--map-auto", "--map-root-user", "--mount", "--pid", "--fork"', src)
    assert "sudo" not in src
    print("debian_toolroot self-test OK")


if __name__ == "__main__":
    main()
