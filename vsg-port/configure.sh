#!/usr/bin/env bash
#
# Configures a build of the client and the server with the libraries from build-deps.sh. Options for CMake can be
# added, for example to get the launcher too, which needs Qt 5:
#
#   vsg-port/configure.sh
#   vsg-port/configure.sh -DBUILD_LAUNCHER=ON -DBUILD_WIZARD=ON -DBUILD_MWINIIMPORTER=ON -DBUILD_BROWSER=ON
#   DEPS=~/libs BUILD=~/tes3mp-build vsg-port/configure.sh

set -euo pipefail

SRC="$(cd "$(dirname "$0")/.." && pwd)"
DEPS="${DEPS:-$SRC/deps}"
BUILD="${BUILD:-$SRC/build}"

# FindRakNet only looks at the environment
export RAKNET_ROOT="$DEPS/CrabNet/install"

cmake -Wno-dev -S "$SRC" -B "$BUILD" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_POLICY_VERSION_MINIMUM=3.5 \
  -DBUILD_LAUNCHER=OFF -DBUILD_WIZARD=OFF -DBUILD_MWINIIMPORTER=OFF -DBUILD_BROWSER=OFF -DBUILD_OPENCS=OFF \
  -DBUILD_ESSIMPORTER=OFF -DBUILD_BSATOOL=OFF -DBUILD_ESMTOOL=OFF -DBUILD_NIFTEST=OFF \
  -DBULLET_ROOT="$DEPS/bullet-double/install" \
  -DMyGUI_INCLUDE_DIR="$DEPS/mygui-src/install/include/MYGUI" \
  -DMyGUI_LIBRARY="$DEPS/mygui-src/install/lib/libMyGUIEngine.so" \
  -DCMAKE_PREFIX_PATH="$DEPS/vsg/install;$DEPS/vsgxchange/install" \
  "$@"
