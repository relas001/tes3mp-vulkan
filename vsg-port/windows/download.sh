#!/usr/bin/env bash
#
# Downloads what the Windows build needs into deps/windows: compiled libraries of MSYS2, SDL2 and the sources of FFmpeg.
# The list is packages.txt. Nothing is installed in the system. Works in Linux and in the CLANG64 shell of MSYS2, like all
# scripts in this folder.

set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
WIN="$(cd "$HERE/../.." && pwd)/deps/windows"
mkdir -p "$WIN"/{downloads,sysroot,casefix,resource/lib}

grep -v '^#' "$HERE/packages.txt" | while read -r sum url; do
  [ -n "$sum" ] || continue
  file="$WIN/downloads/$(basename "$url")"
  if ! echo "$sum  $file" | sha256sum --check --status 2> /dev/null; then
    echo "$(basename "$url")"
    curl --fail --silent --show-error --location --output "$file" "$url"
    echo "$sum  $file" | sha256sum --check --quiet
  fi
  case "$file" in
    *.pkg.tar.zst) tar --zstd -xf "$file" -C "$WIN/sysroot" clang64 ;;
    *.tar.*) tar -xf "$file" -C "$WIN" ;;
  esac
done

# The rest is only for Linux
[ -z "${MSYSTEM:-}" ] || exit 0

# Windows doesn't care about capital letters in file names, some sources rely on that
for name in Control D3Dcompiler DbgHelp DSound Errors Iphlpapi Lmcons Memory MSWSock Process Psapi Windows Winsock2 \
    WinSock2 Ws2tcpip WS2tcpip; do
  echo "#include <${name,,}.h>" > "$WIN/casefix/$name.h"
done

# The headers of the compiler in Linux with the runtime library for Windows
ln -sfn "$(clang -print-resource-dir)/include" "$WIN/resource/include"
ln -sfn "$(echo "$WIN"/sysroot/clang64/lib/clang/*/lib/windows)" "$WIN/resource/lib/windows"
