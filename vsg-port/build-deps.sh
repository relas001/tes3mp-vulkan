#!/usr/bin/env bash
#
# Downloads and builds the libraries that the client needs in a certain version: MyGUI, VulkanSceneGraph, vsgXchange,
# Bullet and CrabNet. They stay in the folder deps, nothing is installed in the system.
#
#   vsg-port/build-deps.sh                             all of them
#   vsg-port/build-deps.sh vsg vsgxchange              only these
#   DEPS=~/libs JOBS=2 vsg-port/build-deps.sh          in another folder, with 2 compiler processes
#   DOWNLOAD_ONLY=1 vsg-port/build-deps.sh             only downloads them, for the Windows build
#
# A library whose folder already exists isn't downloaded again. Delete the folder to start over.

set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
DEPS="${DEPS:-$(dirname "$HERE")/deps}"
JOBS="${JOBS:-$(nproc)}"

# folder, address, tag or commit, patch
fetch() {
  local dir="$DEPS/$1"
  [ -d "$dir" ] && return
  rm -rf "$dir.new"
  # In Windows git may be set up to change the line endings, the patches don't fit then
  git clone --config core.autocrlf=false "$2" "$dir.new"
  git -C "$dir.new" checkout --quiet --detach "$3"
  if [ -n "${4:-}" ]; then
    git -C "$dir.new" apply "$HERE/patches/$4"
  fi
  mv "$dir.new" "$dir"
}

# folder, CMake options
make_library() {
  [ -z "${DOWNLOAD_ONLY:-}" ] || return 0
  local dir="$DEPS/$1"
  shift
  # CMake 4 doesn't accept the old minimum versions of Bullet and CrabNet without the policy option
  cmake -S "$dir" -B "$dir/build" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_POLICY_VERSION_MINIMUM=3.5 \
    -DCMAKE_INSTALL_PREFIX="$dir/install" "$@"
  cmake --build "$dir/build" -j"$JOBS"
  cmake --install "$dir/build"
}

build_mygui() {
  fetch mygui-src https://github.com/MyGUI/mygui.git MyGUI3.4.3 mygui-3.4.3.patch
  make_library mygui-src -DMYGUI_RENDERSYSTEM=1 -DMYGUI_STATIC=OFF -DMYGUI_USE_FREETYPE=ON \
    -DMYGUI_BUILD_DEMOS=OFF -DMYGUI_BUILD_TOOLS=OFF -DMYGUI_BUILD_PLUGINS=OFF -DMYGUI_BUILD_TEST_APP=OFF \
    -DMYGUI_BUILD_UNITTESTS=OFF -DMYGUI_BUILD_WRAPPER=OFF -DMYGUI_INSTALL_DOCS=OFF
}

build_vsg() {
  fetch vsg https://github.com/vsg-dev/VulkanSceneGraph.git v1.1.16 vsg-1.1.16.patch
  make_library vsg -DBUILD_SHARED_LIBS=OFF -DVSG_MAX_DEVICES=1 -DVSG_MAX_INSTRUMENTATION_LEVEL=1
}

build_vsgxchange() {
  fetch vsgxchange https://github.com/vsg-dev/vsgXchange.git 66aeb96 vsgxchange-1.1.14.patch
  make_library vsgxchange -DCMAKE_PREFIX_PATH="$DEPS/vsg/install" -DBUILD_SHARED_LIBS=OFF \
    -DvsgXchange_freetype=ON -DvsgXchange_openexr=OFF -DvsgXchange_assimp=OFF -DvsgXchange_curl=OFF \
    -DvsgXchange_GDAL=OFF -DvsgXchange_draco=OFF -DvsgXchange_ktx=OFF
}

build_bullet() {
  # Version 3.25. It has moved, the old address leads to version 4 now.
  fetch bullet-double https://github.com/bulletphysics/bullet3-legacy.git 2c204c49e56ed15ec5fcfa71d199ab6d6570b3f5
  make_library bullet-double -DUSE_DOUBLE_PRECISION=ON -DBUILD_SHARED_LIBS=OFF \
    -DCMAKE_POSITION_INDEPENDENT_CODE=ON -DBULLET2_MULTITHREADING=OFF -DINSTALL_LIBS=ON \
    -DBUILD_CPU_DEMOS=OFF -DBUILD_BULLET2_DEMOS=OFF -DBUILD_OPENGL3_DEMOS=OFF -DBUILD_EXTRAS=OFF \
    -DBUILD_UNIT_TESTS=OFF -DBUILD_PYBULLET=OFF
}

build_crabnet() {
  fetch CrabNet https://github.com/TES3MP/CrabNet.git 19e6619
  # Newer versions of GCC need this include for uint32_t. No patch, because the file has Windows line endings.
  local file="$DEPS/CrabNet/Source/Utils/_FindFirst.h"
  grep -q '<cstdint>' "$file" || sed -i 's|#include <dirent.h>|&\n#include <cstdint>|' "$file"
  make_library CrabNet -DCRABNET_ENABLE_STATIC=ON -DCRABNET_ENABLE_DLL=ON -DCRABNET_ENABLE_SAMPLES=OFF \
    -DCRABNET_ENABLE_LIBCAT_SECURITY=OFF -DCRABNET_ENABLE_PVS=OFF
}

[ $# -gt 0 ] || set -- mygui vsg vsgxchange bullet crabnet
mkdir -p "$DEPS"
for library in "$@"; do
  echo "== $library"
  "build_$library"
done
