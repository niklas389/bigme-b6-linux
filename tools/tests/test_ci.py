#!/usr/bin/env python3
"""Self-test for the CI pipeline pieces: .github/workflows/packages.yml (static), mainline/fetch.sh (static),
tools/ci_publish.sh (a real run with a throw-away key: first publication, a second one that keeps the first's
packages, refusal of a signing key that is not the committed one) and tools/ci_cache.sh (with the Debian tool
root: a tree with foreign owners survives save and restore)."""
import concurrent.futures
import os
import re
import shutil
import subprocess
import sys
import tempfile

REPO = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
TR = os.path.join(REPO, "work", "debian", "toolroot")


def rd(*p):
    return open(os.path.join(REPO, *p)).read()


def run(*a, **k):
    return subprocess.run(a, capture_output=True, text=True, **k)


def static():
    w = rd(".github", "workflows", "packages.yml")
    # every action pinned to a commit; no credentials left in the checkout
    uses = re.findall(r"uses: (\S+)", w)
    assert len(uses) >= 8 and all(re.fullmatch(r"actions/[a-z/-]+@[0-9a-f]{40}", u) for u in uses), uses
    assert w.count("persist-credentials: false") == w.count("actions/checkout@")
    # least privilege: read-only by default, Pages rights only in the publish job
    assert "\npermissions:\n  contents: read\n" in w
    build, publish = w[w.index("\n  build:"):w.index("\n  publish:")], w[w.index("\n  publish:"):]
    assert "pages: write" not in build and "secrets." not in build and "pages: write" in publish
    # publishing: only for a version tag or a manual run that asks for it; the secret only in that job's step
    assert "if: github.ref_type == 'tag' || (github.event_name == 'workflow_dispatch' && inputs.publish)" in publish
    assert w.count("secrets.") == 1 and "B6_APT_SIGNING_KEY: ${{ secrets.APT_SIGNING_KEY }}" in publish
    assert "tags: ['v[0-9]*']" in w and "pull_request:" in w and "pull_request_target" not in w
    for step in ("tools/debian_toolroot.py build", "qt/sdk.sh", "mainline/fetch.sh", "mainline/build.sh",
                 "debian/pkg.sh", "debian/koreader-deb.sh", "tools/run_tests.sh", "tools/ci_publish.sh debs site"):
        assert step in w, step
    # nothing from a device: the workflow names no dump, panel data or firmware
    for bad in ("dumps/", "waveform", "work/super", "firmware-deb", "B6_PANEL_TESTS"):
        assert bad not in w.replace("no panel data, no firmware", ""), bad
    for f in re.findall(r"hashFiles\(([^)]*)\)", w):
        for name in re.findall(r"'([^']+)'", f):
            if name.startswith("work/"):                  # built in the run (is there something to save?)
                continue
            assert os.path.exists(os.path.join(REPO, name)), name

    f = rd("mainline", "fetch.sh")
    assert len(re.findall(r"\b[0-9a-f]{64}\b", f)) >= 4 and f.count("sha256sum -c") >= 5
    assert "cdn.kernel.org" in f and "snapshot.debian.org" in f
    kver = re.search(r"KVER=\$\{KVER:-([0-9.]+)\}", f).group(1)
    assert re.search(r"KVER=\$\{KVER:-%s\}" % re.escape(kver), rd("mainline", "build.sh")), "kernel versions differ"
    p = rd("tools", "ci_publish.sh")
    assert "set -x" not in p and "echo \"$B6_APT_SIGNING_KEY\"" not in p
    assert p.index("--list-secret-keys \"$WANT\"") < p.index("aptrepo.py\" sign")


def gpg_env(home):
    os.makedirs(home, mode=0o700)
    return dict(os.environ, GNUPGHOME=home)


def secret(env, name):
    r = run("gpg", "--batch", "--passphrase", "", "--quick-generate-key", name, "ed25519", "sign", "1d", env=env)
    assert r.returncode == 0, r
    return (subprocess.run(["gpg", "--batch", "--armor", "--export-secret-keys", name], env=env,
                           capture_output=True, text=True).stdout,
            subprocess.run(["gpg", "--batch", "--armor", "--export", name], env=env,
                           capture_output=True, text=True).stdout)


def publish(t):
    sys.path.insert(0, os.path.join(REPO, "tools"))
    root = os.path.join(t, "root")
    os.makedirs(os.path.join(root, "usr/share/b6"))
    open(os.path.join(root, "usr/share/b6/x"), "w").write("1\n")

    def deb(d, version):
        os.makedirs(d)
        r = run(sys.executable, os.path.join(REPO, "tools", "mkdeb.py"), root, "-o", os.path.join(d, "x.deb"),
                "--name", "b6-x", "--version", version, "--arch", "arm64", "--description", "x")
        assert r.returncode == 0, r
    sec, pub = secret(gpg_env(os.path.join(t, "g1")), "archive")
    sec2, _ = secret(gpg_env(os.path.join(t, "g2")), "someone else")
    key = os.path.join(t, "b6-archive.asc")
    open(key, "w").write(pub)
    live = os.path.join(t, "live")                           # what the site serves now: nothing yet
    env = dict(os.environ, B6_ARCHIVE_KEY=key, B6_APT_URL="file://" + live, B6_APT_SIGNING_KEY=sec,
               GNUPGHOME=os.path.join(t, "unused"))
    deb(os.path.join(t, "d1"), "1.0")
    site = os.path.join(t, "site1")
    r = run("sh", os.path.join(REPO, "tools", "ci_publish.sh"), os.path.join(t, "d1"), site, env=env)
    assert r.returncode == 0 and "1 packages" in r.stdout, r
    assert sec.split("\n")[2][:20] not in r.stdout + r.stderr          # the key is never printed
    for f in ("dists/stable/InRelease", "dists/stable/Release.gpg", "b6-archive.asc", "index.html",
              "pool/main/b6-x_1.0_arm64.deb"):
        assert os.path.exists(os.path.join(site, f)), f
    html = open(os.path.join(site, "index.html")).read()
    assert "b6-x" in html and "Signed-By: /usr/share/keyrings/b6-archive.asc" in html
    assert not os.path.exists(os.path.join(t, "unused"))          # the caller's GnuPG home was not used
    # second publication: the first one's package is fetched from the live site and stays
    shutil.copytree(site, live)
    deb(os.path.join(t, "d2"), "1.1")
    site2 = os.path.join(t, "site2")
    r = run("sh", os.path.join(REPO, "tools", "ci_publish.sh"), os.path.join(t, "d2"), site2, env=env)
    assert r.returncode == 0 and "2 packages" in r.stdout, r
    assert sorted(os.listdir(os.path.join(site2, "pool/main"))) == ["b6-x_1.0_arm64.deb", "b6-x_1.1_arm64.deb"]
    # a key that is not the committed one, or none: refused, nothing signed
    for bad in (sec2, "not a key"):
        site3 = os.path.join(t, "site3")
        r = run("sh", os.path.join(REPO, "tools", "ci_publish.sh"), os.path.join(t, "d2"), site3,
                env=dict(env, B6_APT_SIGNING_KEY=bad))
        assert r.returncode != 0 and not os.path.exists(os.path.join(site3, "dists/stable/InRelease")), r
        shutil.rmtree(site3, ignore_errors=True)
    r = run("sh", os.path.join(REPO, "tools", "ci_publish.sh"), os.path.join(t, "d2"), os.path.join(t, "s4"),
            env=dict(env, B6_ARCHIVE_KEY=os.path.join(t, "none.asc")))
    assert r.returncode != 0 and "create the key first" in r.stderr, r


def runner(t):
    """run_tests.sh: a failure that passes alone is reported as repeated, a real one fails the run"""
    def test(name, body):
        p = os.path.join(t, name + ".py")
        open(p, "w").write(body)
        return p
    flag = os.path.join(t, "flag")
    good = test("test_good", "print('ok')\n")
    flaky = test("test_flaky", "import os,sys\nf=%r\nif not os.path.exists(f):\n open(f,'w'); sys.exit(1)\n" % flag)
    bad = test("test_bad", "import sys\nprint('why it fails')\nsys.exit(1)\n")
    env = dict(os.environ, B6_TEST_LOGS=os.path.join(t, "logs"))
    sh = os.path.join(REPO, "tools", "run_tests.sh")
    r = run("sh", sh, "-j", "2", good, flaky, env=env)
    assert r.returncode == 0 and "2 run, 0 failed, repeated alone and passed: test_flaky" in r.stdout, r
    r = run("sh", sh, good, bad, env=env)
    assert r.returncode == 1 and "FAILED test_bad" in r.stdout and "why it fails" in r.stdout and "1 failed" in r.stdout, r


def fortify():
    """our user-space programs compile without warnings at Ubuntu's default (_FORTIFY_SOURCE=3 when optimizing):
    CI builds with it, Arch's compiler does not set it"""
    cc = shutil.which("aarch64-linux-gnu-gcc")
    if not cc:
        return False
    files = [f for f in run("git", "ls-files", "*.c", cwd=REPO).stdout.split()
             if not f.startswith(("mainline/drivers/", "kmod/", "ui/"))]        # kernel code; LVGL sources
    assert "mainline/init-test.c" in files and "einkd/einkd.c" in files and len(files) > 20, files

    def one(f):
        r = run(cc, "-Os", "-U_FORTIFY_SOURCE", "-D_FORTIFY_SOURCE=3", "-Wall", "-Wextra", "-Werror",
                "-Imainline/eink", "-c", "-o", "/dev/null", f, cwd=REPO)
        return f, r.returncode, r.stderr
    with concurrent.futures.ThreadPoolExecutor(min(8, os.cpu_count() or 1)) as ex:
        for f, rc, err in ex.map(one, files):
            assert rc == 0, (f, err[:600])
    return True


def cache(t):
    def tr(cmd):
        return run(sys.executable, os.path.join(REPO, "tools", "debian_toolroot.py"), "run", TR, "sh", "-c", cmd)
    rel = "/work/" + os.path.relpath(t, os.path.join(REPO, "work"))
    r = tr("mkdir -p %s/tree/a && echo hi > %s/tree/a/f && chown 100:101 %s/tree/a/f && chmod 0640 %s/tree/a/f && "
           "ln -s f %s/tree/a/l" % ((rel,) * 5))
    assert r.returncode == 0, r
    ar = os.path.join(t, "c", "tree.tar.zst")
    script = os.path.join(REPO, "tools", "ci_cache.sh")
    assert run("sh", script, "restore", os.path.join(t, "tree"), ar).returncode == 1          # no archive yet
    r = run("sh", script, "save", os.path.join(t, "tree"), ar)
    assert r.returncode == 0 and os.path.getsize(ar) > 0, r
    assert tr("rm -rf %s/tree" % rel).returncode == 0
    r = run("sh", script, "restore", os.path.join(t, "tree"), ar)
    assert r.returncode == 0, r
    r = tr("stat -c '%%u:%%g %%a' %s/tree/a/f; readlink %s/tree/a/l; cat %s/tree/a/f" % (rel, rel, rel))
    assert r.stdout.split("\n")[:3] == ["100:101 640", "f", "hi"], r
    with open(ar, "wb") as f:                                # a damaged archive: removed, the caller builds
        f.write(b"junk")
    assert run("sh", script, "restore", os.path.join(t, "tree"), ar).returncode == 1 and not os.path.exists(ar)
    assert run("sh", script, "save", "/etc", ar).returncode == 2
    tr("rm -rf %s/tree" % rel)


def main():
    static()
    base = os.path.join(REPO, "work", "tmp")
    os.makedirs(base, exist_ok=True)
    t = tempfile.mkdtemp(dir=base)
    how = []
    try:
        runner(t)
        if fortify():
            how.append("programs at Ubuntu's fortify level")
        if shutil.which("gpg"):
            publish(t)
            how.append("publish run")
        if os.path.exists(os.path.join(TR, "usr/bin/zstd")):
            cache(t)
            how.append("tree cache")
    finally:
        subprocess.run([sys.executable, os.path.join(REPO, "tools", "debian_toolroot.py"), "run", TR, "rm", "-rf",
                        "/work/" + os.path.relpath(t, os.path.join(REPO, "work"))], capture_output=True)
        shutil.rmtree(t, ignore_errors=True)
    print("ci self-test OK (static%s)" % "".join(", " + h for h in how))


if __name__ == "__main__":
    main()
