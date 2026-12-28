# Packages, APT archive, CI

State 2026-12-26: **first release v1.0.0 published** (tag on 95a2447; archive on GitHub Pages, signature and hashes
checked from the laptop). The owner's reader was installed from scratch with an image made of exactly those
packages (main and rescue root) and runs the release kernel; `apt-get update` and Settings → System updates work
("up to date"). **Update 1.0.0 → 1.0.1 installed by the owner through Settings 2026-12-26** (certain: five packages,
kernel in the other slot, trial boot marked good, no failed unit).

Decisions (owner, 2026-12-25): public repository, archive on GitHub Pages, kernel built in the pipeline with no panel data in the boot image, publishing on version tags.

## What is built

`debian/pkg.sh [OUTDIR]` builds the B6's own packages from this repository and pinned downloads only
(`tools/mkdeb.py`, pure Python: no dpkg on the build host):

| Package | Content |
|---|---|
| `b6-base` | scripts (`/usr/local/sbin`), configuration, units, udev and tmpfiles rules, static helpers, MTP responder, APT source + archive key |
| `b6-einkd` | `einkd`, `einkctl`, `einkterm`, console font, sleep picture |
| `b6-release` | only the version of the release (Settings → Info → System version); new in every release |
| `b6-ui` | `b6-system`, `b6-launcher`, `b6-settings` + helper, `b6-clockfont`, einkd Qt platform plugin, polkit rules |
| `b6-ui-fonts` | icon fonts (6.7 MB of what was an 8 MB `b6-ui`) |
| `b6-koreader-port` | KOReader port (frontend, plugins), `b6-koreader`, unit; needs `koreader` |
| `b6-kernel` | the signed mainline boot image; installing it runs `b6-kernel install` (other slot, trial boot) |
| `koreader` | KOReader's official arm64 release repacked without desktop dependencies (`debian/koreader-deb.sh`) |

Rules:

- Version: a tag `vX` on the commit gives `X` (e.g. `v2026.12.1` → `2026.12.1`); every other commit gives
  `0~git<count>.<hash>`, which sorts below every tagged version. The packages depend on each other
  with `>=` the version that was current when they were built (exactly the same version up to 1.2.1).
- **Only changed packages are released** (since 1.2.2). CI fetches the published archive and builds everything; `tools/pkgsame.py`
  compares each package with its newest published version (files, modes, scripts, control fields; not: version, file times,
  AVB data of the boot image). Same content: the published `.deb` is used again. So the packages have different versions;
  `b6-release` says which release a reader runs. A change of Settings only is a 1.4 MB update instead of 35 MB, and
  no new kernel is written.
  This needs builds that give the same bytes again: dates inside binaries come from the last commit of their sources
  (`tools/src_epoch.sh`), the kernel gets a fixed builder name with `B6_REPRODUCIBLE=1` (CI). A build that still differs is
  released as changed: larger update, nothing wrong. Checked 2026-12-28: kernel built twice gives the same image (certain; an incremental
  build), two CI runs of one commit differed only in those dates and the builder name (certain).
- Paths are the ones the image has always had (`/usr/local`, `/etc`, `/usr/share/b6`).
- Configuration that a user changes (`/etc/b6-*.conf`, `/etc/default/einkd`, …) is a conffile: an update keeps
  the local file (Settings' updater runs apt with `--force-confdef --force-confold`). Units, udev rules and
  polkit rules are ordinary files and follow the package.
- Units are enabled at the first installation only. A package never starts or restarts a service; the new
  files take effect at the next service start or reboot (`/run/reboot-required` is written at first install
  and by `b6-kernel`; Settings shows "restart advised").
- `b6-kernel` writes the slot that is not booted and arms a 3-try trial; a kernel that does not come up falls
  back to the running one (`docs/debian.md` "One root"). In an image build (no boot slots) it only unpacks.
- The image build (`debian/build.sh`) installs these same packages; its own stage holds only what differs
  between roots (`fstab`, `hostname`, `hosts`), the SSH server defaults (key login only: a file of Debian's
  `dropbear` package) and the local extras below.

Not in any package and not in CI (may not be redistributed, or belongs to one device): CONNSYS firmware
(`debian/firmware-deb.sh`, local package from the device's own vendor partition), Bigme's colour table, Amazon
fonts, the boot logo, waveform and dither map (`b6-panel-data` copies the waveform from the device's own
partition), SSH keys, WiFi networks, per-chip CPU voltages.

`B6_PKGDIR=DIR sh debian/build.sh` builds the image from finished packages (a published release: one version of each
of the eight) instead of building them.

## Archive

`tools/aptrepo.py` writes a flat-pool archive (`pool/main/*.deb`, `dists/stable/…`), `tools/ci_publish.sh DEBDIR
SITE` makes the static site: it first fetches the packages already published (so older versions stay
installable), adds the new ones, keeps the 3 highest versions of each package (`B6_APT_KEEP`), signs
`InRelease`/`Release.gpg` and checks the signature against `debian/b6-archive.asc`. A version that is already
published is never replaced. The reader's source (`/etc/apt/sources.list.d/b6.sources`, in `b6-base` once the key
file exists) trusts only that key (`Signed-By`).

Trust: whoever holds the archive's secret key can install software as root on every reader that uses the
archive. The secret key exists in two places only: the owner's own storage and the repository secret
`APT_SIGNING_KEY`. Only the `publish` job reads it, only for tags and manual runs; pull requests never see it.

## CI (`.github/workflows/packages.yml`)

Every push and pull request: host packages → Debian tool root → Qt SDK roots (cached as archives:
`tools/ci_cache.sh`) → `mainline/fetch.sh` (kernel source, busybox, avbtool; SHA-256 pinned) →
`mainline/build.sh` → `debian/pkg.sh` + `debian/koreader-deb.sh` → all self-tests → the `.deb` files as a
workflow artifact (30 days). A tag `v[0-9]*` or a manual run with "publish" additionally runs `publish`:
`tools/ci_publish.sh` and the deployment to GitHub Pages. Actions are pinned to commits.

The boot image is signed with a test key made in the run (the unlocked boot loader accepts any key; the AVB
footer only has to exist, `docs/first-boot.md`).

## One-time setup (owner)

1. Archive key (on the laptop; no passphrase, because CI must use it unattended; no expiry, because a reader
   with an expired key cannot fetch the update that would bring a new one):

       export GNUPGHOME=$(mktemp -d)
       gpg --batch --passphrase '' --quick-generate-key 'bigme-b6-linux archive' ed25519 sign never
       gpg --armor --export 'bigme-b6-linux archive' > debian/b6-archive.asc
       gpg --armor --export-secret-keys 'bigme-b6-linux archive' | gh secret set APT_SIGNING_KEY
       gpg --armor --export-secret-keys 'bigme-b6-linux archive' > ~/b6-archive-secret.asc   # move to safe storage
       gpgconf --kill all; rm -rf "$GNUPGHOME"; unset GNUPGHOME

   Commit `debian/b6-archive.asc` (public half). The secret half never goes into the repository or a chat.
2. Repository public: Settings → General → Danger Zone → Change visibility.
3. Pages: Settings → Pages → Source "GitHub Actions". Settings → Environments → `github-pages` → deployment
   branches and tags: add the tag rule `v*` (by default only the default branch may deploy).
4. First release: `git tag v2026.12.1 && git push origin main v2026.12.1`.

## Moving an installed reader to the packages

A reader installed before the packages existed has the same files without an owner. Once:

    dpkg -i --force-confold b6-base_*.deb b6-einkd_*.deb b6-ui_*.deb b6-koreader-port_*.deb

(`koreader` is already a package there.) Existing configuration stays; from then on Settings → System updates
brings new versions. `b6-kernel` is installed the same way and writes the other boot slot.

Done on the owner's reader 2026-12-25 (certain): local settings unchanged (the package's versions lie beside them as
`*.dpkg-dist`), no service restarted, `b6-kernel` wrote slot a, trial boot marked good. Backup of the replaced
files: `/root/b6-pkgs/before.tar.gz`.

Until the first release the archive answers 404 and `apt-get update` fails (exit 100), also in Settings. On the
reader the source is therefore switched off: first line `Enabled: no` in `/etc/apt/sources.list.d/b6.sources`.
After the first release remove that line (the file is then the package's again):

    sed -i '/^Enabled: no$/d' /etc/apt/sources.list.d/b6.sources && apt-get update

## Open

- An image installation does not write the kernel slots: run `b6-kernel install /usr/lib/b6/boot/b6-mainline.img` once
  afterwards.
- The rescue system is updated after an upgrade in Settings (`b6-rescue update`, `docs/debian.md` "Rescue system"); its factory
  image is not.
- CONNSYS firmware for a reader set up by someone else: a tool that takes it from that reader's own vendor
  partition (today: `debian/firmware-deb.sh` from a dump on the host).
