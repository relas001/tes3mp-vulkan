#!/usr/bin/env bash
#
# Configures the Windows build of the client, the launcher, the installation wizard and the server list. Options for
# CMake can be added.
#
#   vsg-port/windows/configure.sh
#   BUILD=~/tes3mp-windows vsg-port/windows/configure.sh

set -euo pipefail

# The programs of MSYS2 need the paths of Windows, pwd -W prints them
HERE="$(cd "$(dirname "$0")" && pwd ${MSYSTEM:+-W})"
SRC="$(cd "$HERE/../.." && pwd ${MSYSTEM:+-W})"
WIN="$SRC/deps/windows"
BUILD="${BUILD:-$SRC/build-windows}"

export RAKNET_ROOT="$WIN/libs/CrabNet" SDL2DIR="$(echo "$WIN"/SDL2-*/x86_64-w64-mingw32)"

# The line numbers are for crash reports, see BUILDING.md. pack.py removes them from the files for the players.
cmake -Wno-dev -S "$SRC" -B "$BUILD" -G Ninja -DCMAKE_TOOLCHAIN_FILE="$HERE/toolchain.cmake" \
  -DCMAKE_PROJECT_INCLUDE="$HERE/host-qt.cmake" -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_CXX_FLAGS_RELEASE="-O3 -DNDEBUG -gline-tables-only" -DCMAKE_POLICY_VERSION_MINIMUM=3.5 \
  -DBUILD_LAUNCHER=ON -DBUILD_WIZARD=ON -DBUILD_MWINIIMPORTER=ON -DBUILD_BROWSER=ON -DBUILD_OPENMW_MP=OFF \
  -DBUILD_OPENCS=OFF -DBUILD_ESSIMPORTER=OFF -DBUILD_BSATOOL=OFF -DBUILD_ESMTOOL=OFF -DBUILD_NIFTEST=OFF \
  -DBOOST_STATIC=ON -DBULLET_ROOT="$WIN/libs/bullet-double" \
  -DMYGUI_STATIC=ON -DMyGUI_INCLUDE_DIR="$WIN/libs/mygui-src/include/MYGUI" \
  -DMyGUI_LIBRARY="$WIN/libs/mygui-src/lib/Release/libMyGUIEngineStatic.a" \
  -DVulkan_INCLUDE_DIR="$WIN/libs/vulkan/include" \
  -DVulkan_LIBRARY="$WIN/sysroot/clang64/lib/libvulkan-1.dll.a" \
  -DCMAKE_PREFIX_PATH="$WIN/libs/vsg;$WIN/libs/vsgxchange;$WIN/libs/ffmpeg" \
  "$@"
