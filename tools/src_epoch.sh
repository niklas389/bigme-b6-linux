#!/bin/sh
# tools/src_epoch.sh PATH...: time (seconds since 1970) of the last commit that touched one of these paths of the
# repository. Used as the build date inside our binaries (Qt resources, umtprd, kernel): the same sources give the
# same bytes, and a new date only appears when something was changed (debian/pkg.sh, tools/pkgsame.py).
# Without git history: 1767225600 (2026-01-01).
cd "$(dirname "$0")/.." || exit 1
t=$(git log -1 --format=%ct -- "$@" 2>/dev/null)
echo "${t:-1767225600}"
