#!/bin/sh
# tools/ci_cache.sh save|restore DIR ARCHIVE: pack or unpack a root tree that mmdebstrap built in the tool root
# (work/qt/sdk-*: files owned by the sub-uid range, which the CI cache action can neither read nor restore).
# tar and zstd run inside the tool root's user namespace, so owners and modes survive. DIR and ARCHIVE must be
# under work/ (the only part of the repository the tool root can write). restore: 0 and the tree when the
# archive exists, 1 when it does not; an archive that does not unpack is removed (the caller then builds).
# Test: tools/tests/test_ci.py.
set -eu
REPO=$(cd "$(dirname "$0")/.." && pwd)
TR=${TOOLROOT:-$REPO/work/debian/toolroot}
[ $# = 3 ] || { echo "usage: $0 save|restore DIR ARCHIVE" >&2; exit 2; }
abs() { case $1 in /*) echo "$1" ;; *) echo "$PWD/$1" ;; esac; }
DIR=$(abs "$2"); AR=$(abs "$3")
for p in "$DIR" "$AR"; do
	case $p in "$REPO"/work/*) ;; *) echo "ci_cache: $p is not under $REPO/work" >&2; exit 2 ;; esac
done
in_tr() { echo "/work/${1#"$REPO"/work/}"; }
run() { python3 "$REPO/tools/debian_toolroot.py" run "$TR" sh -c "$1"; }
case $1 in
save)
	[ -d "$DIR" ] || { echo "ci_cache: no such directory: $DIR" >&2; exit 1; }
	mkdir -p "$(dirname "$AR")"
	run "tar -C '$(in_tr "$(dirname "$DIR")")' -cf - '$(basename "$DIR")' | zstd -q -T0 -3 -o '$(in_tr "$AR").part' -f"
	mv "$AR.part" "$AR"
	;;
restore)
	[ -f "$AR" ] || exit 1
	mkdir -p "$(dirname "$DIR")"
	if run "rm -rf '$(in_tr "$DIR")' && zstd -q -dc '$(in_tr "$AR")' | tar -C '$(in_tr "$(dirname "$DIR")")' -xpf -" &&
		[ -d "$DIR" ]; then exit 0; fi
	echo "ci_cache: $AR does not unpack: removed" >&2
	run "rm -rf '$(in_tr "$DIR")'" || true
	rm -f "$AR"
	exit 1
	;;
*) echo "usage: $0 save|restore DIR ARCHIVE" >&2; exit 2 ;;
esac
