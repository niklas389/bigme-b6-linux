#!/usr/bin/env python3
"""Self-test for tools/mkdeb.py (pure-Python .deb builder) and tools/aptrepo.py (APT archive index).
Structure checks always; with the Debian tool root (work/debian/toolroot): dpkg-deb reads the package and lists
the same files, and apt (signed archive, key from a temporary gpg home) updates from the archive, sees the
candidate version and downloads the package; an archive signed with another key is refused."""
import gzip
import os
import shutil
import subprocess
import sys
import tempfile

REPO = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
MKDEB = os.path.join(REPO, "tools", "mkdeb.py")
APTREPO = os.path.join(REPO, "tools", "aptrepo.py")
TR = os.path.join(REPO, "work", "debian", "toolroot")
sys.path.insert(0, os.path.join(REPO, "tools"))
import aptrepo  # noqa: E402


def run(*a, **k):
    return subprocess.run(a, capture_output=True, text=True, **k)


def stage(t, text=b"#!/bin/sh\necho hi\n"):
    r = os.path.join(t, "root")
    os.makedirs(os.path.join(r, "usr/local/bin"))
    os.makedirs(os.path.join(r, "etc"))
    with open(os.path.join(r, "usr/local/bin/b6-hello"), "wb") as f:
        f.write(text)
    os.chmod(os.path.join(r, "usr/local/bin/b6-hello"), 0o755)
    open(os.path.join(r, "etc/b6-hello.conf"), "w").write("A=1\n")
    os.symlink("b6-hello", os.path.join(r, "usr/local/bin/b6-hi"))
    return r


def mk(root, out, version="1.2-1", extra=()):
    post = os.path.join(os.path.dirname(out), "postinst")
    open(post, "w").write("#!/bin/sh\nexit 0\n")
    return run(sys.executable, MKDEB, root, "-o", out, "--name", "b6-hello", "--version", version, "--arch", "arm64",
               "--description", "Test package\\nLong text.\\n\\nSecond paragraph.", "--depends", "libc6",
               "--conffile", "/etc/b6-hello.conf", "--script", "postinst=" + post, *extra)


def in_tr(p):
    return "/work/" + os.path.relpath(p, os.path.join(REPO, "work"))


def tr(*cmd):
    return run(sys.executable, os.path.join(REPO, "tools", "debian_toolroot.py"), "run", TR, *cmd)


def main():
    base = os.path.join(REPO, "work", "tmp")
    os.makedirs(base, exist_ok=True)
    t = tempfile.mkdtemp(dir=base)
    try:
        root = stage(t)
        deb = os.path.join(t, "a.deb")
        r = mk(root, deb)
        assert r.returncode == 0, r
        ctl = aptrepo.fields(deb)
        assert "Package: b6-hello\nVersion: 1.2-1\nArchitecture: arm64\n" in ctl and "Depends: libc6" in ctl
        assert ctl.endswith("Description: Test package\n Long text.\n .\n Second paragraph."), ctl
        m = aptrepo.ar_members(open(deb, "rb").read())
        assert list(m) == ["debian-binary", "control.tar.xz", "data.tar.xz"] and m["debian-binary"] == b"2.0\n"
        deb2 = os.path.join(t, "b.deb")
        assert mk(root, deb2).returncode == 0 and open(deb2, "rb").read() == open(deb, "rb").read(), "not reproducible"
        for bad in (["--conffile", "/etc/none"], ["--field", "nocolon"], ["--script", "postinst=/none"]):
            assert mk(root, deb2, extra=bad).returncode != 0, bad
        assert mk(root, deb2, version="v1").returncode != 0

        # archive: pool + index; the same version with other content is refused; a new version is added
        repo = os.path.join(t, "repo")
        r = run(sys.executable, APTREPO, "build", repo, deb)
        assert r.returncode == 0 and "1 package(s)" in r.stdout, r
        pk = open(os.path.join(repo, "dists/stable/main/binary-arm64/Packages")).read()
        assert "Filename: pool/main/b6-hello_1.2-1_arm64.deb" in pk and "SHA256: " in pk
        assert gzip.open(os.path.join(repo, "dists/stable/main/binary-arm64/Packages.gz")).read().decode() == pk
        rel = open(os.path.join(repo, "dists/stable/Release")).read()
        assert "Architectures: arm64" in rel and "main/binary-arm64/Packages.gz" in rel
        root2 = stage(os.path.join(t, "x"), b"#!/bin/sh\necho changed\n")
        other = os.path.join(t, "c.deb")
        assert mk(root2, other).returncode == 0
        r = run(sys.executable, APTREPO, "build", repo, other, "--strict")
        assert r.returncode != 0 and "raise the version" in r.stderr, r
        before = open(os.path.join(repo, "pool/main/b6-hello_1.2-1_arm64.deb"), "rb").read()
        r = run(sys.executable, APTREPO, "build", repo, other)
        assert r.returncode == 0 and "the published file stays" in r.stdout, r
        assert open(os.path.join(repo, "pool/main/b6-hello_1.2-1_arm64.deb"), "rb").read() == before
        newer = os.path.join(t, "d.deb")
        assert mk(root2, newer, version="1.3-1").returncode == 0
        r = run(sys.executable, APTREPO, "build", repo, newer)
        assert r.returncode == 0 and "2 package(s)" in r.stdout, r

        # Debian version order (dpkg's rules); with the tool root also against dpkg itself
        order = ["0~git9.aa", "0~git10.aa", "0~git435.294b18fe", "0", "1.0~rc1", "1.0", "1.0-1", "1.0-1+b6.1", "1.0-2",
                 "1.0a", "1.0+x", "1.0.1", "2026.12.1", "2026.12.2", "2026.12.10", "1:0.1"]
        for i, x in enumerate(order):
            for j, y in enumerate(order):
                assert aptrepo.vercmp(x, y) == (i > j) - (i < j), (x, y)
        # pull: a published archive's packages come back, checked; then --keep prunes old versions
        copy = os.path.join(t, "copy")
        r = run(sys.executable, APTREPO, "pull", "file://" + repo, copy)
        assert r.returncode == 0 and "2 published package(s)" in r.stdout, r
        assert sorted(os.listdir(os.path.join(copy, "pool/main"))) == sorted(os.listdir(os.path.join(repo, "pool/main")))
        r = run(sys.executable, APTREPO, "pull", "file://" + os.path.join(t, "nothing"), os.path.join(t, "copy2"))
        assert r.returncode == 0 and "no archive" in r.stdout, r
        newest = os.path.join(t, "e.deb")
        assert mk(root2, newest, version="1.10-1").returncode == 0
        r = run(sys.executable, APTREPO, "build", copy, newest, "--keep", "2")
        assert r.returncode == 0 and "2 package(s)" in r.stdout, r
        assert sorted(os.listdir(os.path.join(copy, "pool/main"))) == ["b6-hello_1.10-1_arm64.deb",
                                                                       "b6-hello_1.3-1_arm64.deb"]
        bad = os.path.join(t, "badrepo")
        shutil.copytree(copy, bad)
        with open(os.path.join(bad, "pool/main/b6-hello_1.3-1_arm64.deb"), "ab") as f:
            f.write(b"x")
        r = run(sys.executable, APTREPO, "pull", "file://" + bad, os.path.join(t, "copy3"))
        assert r.returncode != 0 and "differs from the index" in r.stderr, r

        how = "structure only (no tool root)"
        if os.path.exists(os.path.join(TR, "usr/bin/dpkg-deb")) and shutil.which("gpg"):
            for x, y in (("1.0~rc1", "1.0"), ("1.0-1+b6.1", "1.0-2"), ("0~git435.294b18fe", "2026.12.1"),
                         ("2026.12.2", "2026.12.10"), ("1.0a", "1.0+x"), ("1.0+x", "1.0.1"), ("1.0-2", "1.0a")):
                assert tr("dpkg", "--compare-versions", x, "lt", y).returncode == 0, (x, y)
            r = tr("dpkg-deb", "--info", in_tr(deb))
            assert r.returncode == 0 and "Package: b6-hello" in r.stdout and "postinst" in r.stdout, r
            r = tr("dpkg-deb", "--contents", in_tr(deb))
            assert r.returncode == 0, r
            assert "-rwxr-xr-x root/root" in r.stdout and "./usr/local/bin/b6-hello" in r.stdout
            assert "./usr/local/bin/b6-hi -> b6-hello" in r.stdout and "-rw-r--r-- root/root" in r.stdout
            x = os.path.join(t, "unp")
            r = tr("dpkg-deb", "--control", in_tr(deb), in_tr(x))
            assert r.returncode == 0 and open(os.path.join(x, "conffiles")).read() == "/etc/b6-hello.conf\n", r
            # signed archive read by apt
            gh = os.path.join(t, "gnupg")
            os.makedirs(gh, mode=0o700)
            env = dict(os.environ, GNUPGHOME=gh)
            for name in ("b6 test", "other"):
                r = run("gpg", "--batch", "--passphrase", "", "--quick-generate-key", name, "ed25519", "sign", "1d",
                        env=env)
                assert r.returncode == 0, r
            r = subprocess.run([sys.executable, APTREPO, "sign", repo, "--key", "b6 test"], env=env,
                               capture_output=True, text=True)
            assert r.returncode == 0, r
            key = os.path.join(t, "b6-archive.asc")          # armored, as the reader's package ships it
            with open(key, "wb") as f:
                f.write(subprocess.run(["gpg", "--armor", "--export", "b6 test"], env=env, capture_output=True).stdout)
            apt = os.path.join(t, "apt")
            for d in ("lists/partial", "cache/archives/partial", "etc/apt.conf.d", "etc/preferences.d", "state"):
                os.makedirs(os.path.join(apt, d))
            open(os.path.join(apt, "state/status"), "w").close()
            open(os.path.join(apt, "sources.list"), "w").write(
                "deb [arch=arm64 signed-by=%s] file:%s stable main\n" % (in_tr(key), in_tr(repo)))
            opts = ["-o", "Dir::Etc::sourcelist=" + in_tr(os.path.join(apt, "sources.list")),
                    "-o", "Dir::Etc::sourceparts=/nonexistent", "-o", "Dir::State::lists=" + in_tr(apt) + "/lists",
                    "-o", "Dir::Cache=" + in_tr(apt) + "/cache", "-o", "Dir::State::status=" + in_tr(apt) + "/state/status",
                    "-o", "APT::Architecture=arm64", "-o", "APT::Architectures=arm64",
                    "-o", "Dir::Etc::main=/nonexistent", "-o", "Dir::Etc::parts=/nonexistent",
                    "-o", "APT::Sandbox::User=root"]
            r = tr("apt-get", *opts, "update")
            assert r.returncode == 0 and "NO_PUBKEY" not in r.stdout + r.stderr, r
            r = tr("apt-cache", *opts, "policy", "b6-hello")
            assert "Candidate: 1.3-1" in r.stdout, r
            r = tr("sh", "-c", "cd %s && apt-get %s download b6-hello=1.2-1" % (
                in_tr(t), " ".join("'%s'" % o for o in opts)))
            assert r.returncode == 0 and os.path.exists(os.path.join(t, "b6-hello_1.2-1_arm64.deb")), r
            # signed with a key apt was not given: refused
            r = subprocess.run([sys.executable, APTREPO, "sign", repo, "--key", "other"], env=env,
                               capture_output=True, text=True)
            assert r.returncode == 0, r
            r = tr("apt-get", *opts, "update")
            o = r.stdout + r.stderr
            assert r.returncode != 0 or "NO_PUBKEY" in o or "signature verification failed" in o, r
            how = "dpkg-deb and apt in the tool root"
        print("mkdeb + aptrepo self-test OK (%s)" % how)
    finally:
        shutil.rmtree(t, ignore_errors=True)


if __name__ == "__main__":
    main()
