#!/usr/bin/env bash
#
# Builds the libraries of the client for Windows, from the same sources as in Linux. Run download.sh before.
#
#   vsg-port/windows/build-deps.sh                     all of them
#   vsg-port/windows/build-deps.sh vsg vsgxchange      only these
#   JOBS=2 vsg-port/windows/build-deps.sh              with 2 compiler processes

set -euo pipefail

# The programs of MSYS2 need the paths of Windows, pwd -W prints them
HERE="$(cd "$(dirname "$0")" && pwd ${MSYSTEM:+-W})"
DEPS="$(cd "$HERE/../.." && pwd ${MSYSTEM:+-W})/deps"
WIN="$DEPS/windows"
SYSROOT="$WIN/sysroot/clang64"
JOBS="${JOBS:-$(nproc)}"

# folder in deps, CMake options
make_library() {
  local name="$1"
  shift
  cmake -S "$DEPS/$name" -B "$WIN/build/$name" -G Ninja -DCMAKE_TOOLCHAIN_FILE="$HERE/toolchain.cmake" \
    -DCMAKE_BUILD_TYPE=Release -DCMAKE_POLICY_VERSION_MINIMUM=3.5 -DCMAKE_INSTALL_PREFIX="$WIN/libs/$name" "$@"
  cmake --build "$WIN/build/$name" -j"$JOBS"
  cmake --install "$WIN/build/$name"
}

build_mygui() {
  make_library mygui-src -DMYGUI_RENDERSYSTEM=1 -DMYGUI_STATIC=ON -DMYGUI_USE_FREETYPE=ON \
    -DMYGUI_BUILD_DEMOS=OFF -DMYGUI_BUILD_TOOLS=OFF -DMYGUI_BUILD_PLUGINS=OFF -DMYGUI_BUILD_TEST_APP=OFF \
    -DMYGUI_BUILD_UNITTESTS=OFF -DMYGUI_BUILD_WRAPPER=OFF -DMYGUI_INSTALL_DOCS=OFF
}

VULKAN=(-DVulkan_INCLUDE_DIR="$WIN/libs/vulkan/include" -DVulkan_LIBRARY="$SYSROOT/lib/libvulkan-1.dll.a")

build_vsg() {
  # The headers of Vulkan are the same for all systems
  mkdir -p "$WIN/libs/vulkan/include"
  cp -r "${MSYSTEM_PREFIX:-/usr}"/include/{vulkan,vk_video} "$WIN/libs/vulkan/include/"
  make_library vsg -DBUILD_SHARED_LIBS=OFF -DVSG_MAX_DEVICES=1 -DVSG_MAX_INSTRUMENTATION_LEVEL=1 "${VULKAN[@]}"
}

build_vsgxchange() {
  make_library vsgxchange -DCMAKE_PREFIX_PATH="$WIN/libs/vsg" -DBUILD_SHARED_LIBS=OFF \
    -DvsgXchange_freetype=ON -DvsgXchange_openexr=OFF -DvsgXchange_assimp=OFF -DvsgXchange_curl=OFF \
    -DvsgXchange_GDAL=OFF -DvsgXchange_draco=OFF -DvsgXchange_ktx=OFF "${VULKAN[@]}"
}

build_bullet() {
  make_library bullet-double -DUSE_DOUBLE_PRECISION=ON -DBUILD_SHARED_LIBS=OFF -DUSE_MSVC_RUNTIME_LIBRARY_DLL=ON \
    -DBULLET2_MULTITHREADING=OFF -DINSTALL_LIBS=ON -DBUILD_CPU_DEMOS=OFF -DBUILD_BULLET2_DEMOS=OFF \
    -DBUILD_OPENGL3_DEMOS=OFF -DBUILD_EXTRAS=OFF -DBUILD_UNIT_TESTS=OFF -DBUILD_PYBULLET=OFF
}

build_crabnet() {
  # Its build file wants to know this variable of Windows
  PROGRAMFILES="C:/Program Files" make_library CrabNet -DCRABNET_ENABLE_STATIC=ON -DCRABNET_ENABLE_DLL=OFF \
    -DCRABNET_ENABLE_SAMPLES=OFF -DCRABNET_ENABLE_LIBCAT_SECURITY=OFF -DCRABNET_ENABLE_PVS=OFF
}

# Only what reads sound and video files
build_ffmpeg() {
  local flags="--target=x86_64-w64-windows-gnu --sysroot=$SYSROOT"
  [ -n "${MSYSTEM:-}" ] || flags+=" -resource-dir $WIN/resource"
  mkdir -p "$WIN/build/ffmpeg"
  cd "$WIN/build/ffmpeg"
  "$WIN"/ffmpeg-*/configure --prefix="$WIN/libs/ffmpeg" --arch=x86_64 --target-os=mingw32 --enable-cross-compile \
    --cc="clang $flags" --cxx="clang++ $flags" --host-cc=clang --ar=llvm-ar --ranlib=llvm-ranlib --nm=llvm-nm --strip=llvm-strip \
    --windres=llvm-windres --pkg-config=false \
    --extra-ldflags="-fuse-ld=lld -rtlib=compiler-rt -unwindlib=libunwind" \
    --enable-static --disable-shared --disable-debug --disable-autodetect --disable-x86asm --disable-programs \
    --disable-doc --disable-avdevice --disable-avfilter --disable-network --disable-encoders --disable-muxers \
    --disable-hwaccels --disable-bsfs --disable-protocols --enable-protocol=file
  make -j"$JOBS"
  make install
}

[ $# -gt 0 ] || set -- mygui vsg vsgxchange bullet crabnet ffmpeg
DOWNLOAD_ONLY=1 "$HERE/../build-deps.sh"
for library in "$@"; do
  "build_$library"
done
