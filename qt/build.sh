#!/usr/bin/env bash
# Build the B6 Qt apps (qt/CMakeLists.txt) inside an SDK root (qt/sdk.sh) -> work/qt/build-ARCH, staged install in
# work/qt/stage-ARCH (prefix /usr/local). The sources are read from /repo (read-only), so builds never write the repo.
#   qt/build.sh arm64|amd64 [CMAKE_ARGS...]
set -euo pipefail
REPO=$(cd "$(dirname "$0")/.." && pwd)
ARCH=${1:?usage: qt/build.sh arm64|amd64}; shift
SDK=$REPO/work/qt/sdk-$ARCH
[ -e "$SDK/usr/bin/cmake" ] || "$REPO/qt/sdk.sh" "$ARCH"
TYPE=${BUILD_TYPE:-Release}
# file times inside the compiled resources: the last change of qt/, not the time of the checkout (tools/pkgsame.py)
EPOCH=$("$REPO/tools/src_epoch.sh" qt)
python3 "$REPO/tools/debian_toolroot.py" run "$SDK" sh -ec "
export SOURCE_DATE_EPOCH=$EPOCH QT_RCC_SOURCE_DATE_OVERRIDE=$EPOCH
cmake -S /repo/qt -B /work/qt/build-$ARCH -G Ninja -DCMAKE_BUILD_TYPE=$TYPE -DCMAKE_INSTALL_PREFIX=/usr/local $*
cmake --build /work/qt/build-$ARCH
DESTDIR=/work/qt/stage-$ARCH cmake --install /work/qt/build-$ARCH"
