#!/bin/sh
# tools/ci_publish.sh DEBDIR SITE: the APT archive as a static site (GitHub Pages), signed.
#   1. packages already published at B6_APT_URL are fetched into SITE (older versions stay installable),
#   2. the .deb files of DEBDIR are added, all but the B6_APT_KEEP (3) highest versions of a package dropped,
#   3. the index is signed with the secret key whose public half is debian/b6-archive.asc in this repository
#      (the key the readers trust: b6-base installs it), and the signature is checked against that file,
#   4. the public key and a short index.html are added.
# The secret key comes from the environment (B6_APT_SIGNING_KEY, armored, no passphrase: the CI secret) into a
# temporary GnuPG home that is removed at the end, or from the caller's GnuPG home when the variable is empty.
# It is never printed. A signing key that is not the committed one is refused.
# Test: tools/tests/test_ci.py.
set -eu
REPO=$(cd "$(dirname "$0")/.." && pwd)
[ $# = 2 ] || { echo "usage: $0 DEBDIR SITE" >&2; exit 2; }
DEBS=$1; SITE=$2
URL=${B6_APT_URL:-https://niklas389.github.io/bigme-b6-linux}
PUB=${B6_ARCHIVE_KEY:-$REPO/debian/b6-archive.asc}
KEEP=${B6_APT_KEEP:-3}
[ -f "$PUB" ] || { echo "ci_publish: no public archive key ($PUB): create the key first (docs/packages.md)" >&2; exit 1; }
ls "$DEBS"/*.deb > /dev/null 2>&1 || { echo "ci_publish: no packages in $DEBS" >&2; exit 1; }

TMP=$(mktemp -d)
trap 'gpgconf --homedir "$TMP/gnupg" --kill all 2>/dev/null || true; rm -rf "$TMP"' EXIT
if [ -n "${B6_APT_SIGNING_KEY:-}" ]; then
	mkdir -m 0700 "$TMP/gnupg"
	export GNUPGHOME=$TMP/gnupg
	printf '%s\n' "$B6_APT_SIGNING_KEY" | gpg --batch --quiet --import 2> /dev/null ||
		{ echo "ci_publish: the signing key does not import" >&2; exit 1; }
fi
fpr() { gpg --batch --with-colons --show-keys "$1" 2> /dev/null | awk -F: '$1 == "fpr" { print $10; exit }'; }
WANT=$(fpr "$PUB")
[ -n "$WANT" ] || { echo "ci_publish: $PUB holds no key" >&2; exit 1; }
gpg --batch --with-colons --list-secret-keys "$WANT" > /dev/null 2>&1 ||
	{ echo "ci_publish: no secret key for the archive key $WANT" >&2; exit 1; }

python3 "$REPO/tools/aptrepo.py" pull "$URL" "$SITE"
python3 "$REPO/tools/aptrepo.py" build "$SITE" "$DEBS"/*.deb --keep "$KEEP"
python3 "$REPO/tools/aptrepo.py" sign "$SITE" --key "$WANT"

# the signature as a reader checks it: against the committed public key only
gpg --batch --quiet --no-default-keyring --keyring "$TMP/pub.kbx" --import "$PUB" 2> /dev/null
for f in InRelease; do
	gpg --batch --quiet --no-default-keyring --keyring "$TMP/pub.kbx" --trust-model always \
		--verify "$SITE/dists/stable/$f" 2> /dev/null ||
		{ echo "ci_publish: $f does not verify against $PUB" >&2; exit 1; }
done
gpg --batch --quiet --no-default-keyring --keyring "$TMP/pub.kbx" --trust-model always \
	--verify "$SITE/dists/stable/Release.gpg" "$SITE/dists/stable/Release" 2> /dev/null ||
	{ echo "ci_publish: Release.gpg does not verify" >&2; exit 1; }

cp "$PUB" "$SITE/b6-archive.asc"
: > "$SITE/.nojekyll"
{
	cat <<EOF
<!DOCTYPE html>
<html lang="en"><head><meta charset="utf-8"><title>bigme-b6-linux packages</title>
<meta name="viewport" content="width=device-width, initial-scale=1">
<style>body{font-family:sans-serif;max-width:46rem;margin:2rem auto;padding:0 1rem;line-height:1.5}
pre{background:#f2f2f2;padding:.8rem;overflow-x:auto}td{padding:.1rem 1rem .1rem 0}</style></head><body>
<h1>bigme-b6-linux packages</h1>
<p>APT archive of the Linux system for the Bigme B6 e-ink reader (arm64, Debian trixie). A reader installed
from this project has the source and the key already; Settings → System updates installs new versions.</p>
<p>By hand:</p>
<pre>curl -fsSL $URL/b6-archive.asc -o /usr/share/keyrings/b6-archive.asc
cat &gt; /etc/apt/sources.list.d/b6.sources &lt;&lt;'END'
Types: deb
URIs: $URL
Suites: stable
Components: main
Architectures: arm64
Signed-By: /usr/share/keyrings/b6-archive.asc
END
apt-get update</pre>
<p>Key fingerprint: <code>$WANT</code></p>
<h2>Packages</h2><table>
EOF
	awk '/^Package: /{p=$2} /^Version: /{v=$2} /^Filename: /{printf "<tr><td>%s</td><td>%s</td><td><a href=\"%s\">download</a></td></tr>\n", p, v, $2}' \
		"$SITE/dists/stable/main/binary-arm64/Packages"
	echo "</table></body></html>"
} > "$SITE/index.html"
echo "ci_publish: $SITE ready ($(grep -c '^Package: ' "$SITE/dists/stable/main/binary-arm64/Packages") packages, key $WANT)"
