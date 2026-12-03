#!/usr/bin/env bash
# Fetches and verifies everything needed to cross-compile the Windows x64 plugin on Linux
# with clang-cl + lld-link (see cmake/windows/clang-cl-xwin.cmake). Idempotent: every step
# leaves a stamp and is skipped next time.
#
#   scripts/deps-windows.sh <deps-dir>
#
# Result (<deps-dir>):
#   llvm/bin/       clang-cl, lld-link, llvm-rc, llvm-mt, llvm-lib, ... (links to LLVM 18)
#   xwin/           MSVC CRT + Windows SDK in the /winsysroot layout (splatted by xwin)
#   qt-host/        Qt for Linux, same version as the obs-deps Qt6 (moc, uic, rcc)
#   obs-deps/       obs-deps windows-x64 prebuilt dependencies (SIMDe, ...)
#   obs-deps-qt6/   obs-deps Qt6 windows-x64 (MSVC ABI)
#   obs-sdk/        libobs / obs-frontend-api headers (OBS sources) + import libraries made
#                   from the official OBS release DLLs, with CMake package files
#
# Requirements: bash, curl, unzip, 7z, python3, LLVM 18 (clang-18, llvm-18 tools). lld-link
# is taken from PATH or, if missing, from the distribution package lld-18 (apt-get download,
# no root needed; apt verifies it against the signed archive index).
#
# Running this script accepts the Microsoft license of the MSVC CRT / Windows SDK that xwin
# downloads (https://go.microsoft.com/fwlink/?LinkId=2086102).
set -euo pipefail

DEPS="${1:?usage: $0 <deps-dir>}"
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
mkdir -p "$DEPS/dl"
DEPS="$(cd "$DEPS" && pwd)"
DL="$DEPS/dl"

LLVM_VER="${LLVM_VER:-18}"
LLVM_BIN="${LLVM_BIN:-/usr/lib/llvm-${LLVM_VER}/bin}"

XWIN_VER=0.10.0
XWIN_SHA256=d870eb4b2f390878af6da1ccd3cf321d22fcb72720984853b4be732ae597fc88
# MSVC 14.40 (VS 17.10): the newest STL that still accepts Clang 18.
XWIN_CRT=14.40.17.10
XWIN_SDK=10.0.26100

OBS_VER=32.0.4
OBS_BIN_ZIP="OBS-Studio-${OBS_VER}-Windows-x64.zip"
OBS_BIN_SHA256=fd367a7f156319426f1a600720c1288ad0011da168dff41e0f94dbb18cc1dc0f

QT_VER=6.8.3
QT_HOST_URL="https://download.qt.io/online/qtsdkrepository/linux_x64/desktop/qt6_683/qt6_683/qt.qt6.683.linux_gcc_64/6.8.3-0-202503201345"
QT_HOST_ARCHIVES=(
  "qtbase-Linux-RHEL_8_10-GCC-Linux-RHEL_8_10-X86_64.7z d8fe882cae71284a7ca906b70b42840376882fe96f22fce1ba5a7a70ceeec799"
  "icu-linux-Rhel8.6-x86_64.7z a2543496e1280c6fa348e0791def5026d5bde9e5749d9fc2244866ab0bee8aed"
)

say() { printf '\033[1m==> %s\033[0m\n' "$*"; }
die() { printf 'deps-windows: %s\n' "$*" >&2; exit 1; }

# fetch <url> <file> <sha256>
fetch() {
  local url="$1" out="$DL/$2" sha="$3"
  if [ -f "$out" ] && echo "$sha  $out" | sha256sum -c --status; then
    return 0
  fi
  say "download $url"
  curl -fL --retry 3 -o "$out.part" "$url"
  echo "$sha  $out.part" | sha256sum -c --status || { rm -f "$out.part"; die "SHA-256 mismatch: $url"; }
  mv "$out.part" "$out"
}

for t in curl unzip 7z python3 sha256sum; do
  command -v "$t" >/dev/null || die "missing tool: $t"
done
for t in clang llvm-rc llvm-mt llvm-lib llvm-dlltool llvm-readobj llvm-ar llvm-ranlib; do
  [ -x "$LLVM_BIN/$t" ] || die "missing $LLVM_BIN/$t (install clang-$LLVM_VER and llvm-$LLVM_VER)"
done

# buildspec.json values (versions and hashes shared with the template's CMake)
bs() { python3 -I -c 'import json,sys; d=json.load(open(sys.argv[1]));
for k in sys.argv[2].split("."): d=d[k]
print(d)' "$ROOT/buildspec.json" "$1"; }

# --- 1. LLVM toolchain links ---------------------------------------------------------------
mkdir -p "$DEPS/llvm/bin"
LLD=""
for c in "$(command -v lld-link || true)" "$(command -v "lld-link-$LLVM_VER" || true)" "$LLVM_BIN/lld-link" "$DEPS/llvm/lld/usr/lib/llvm-$LLVM_VER/bin/lld"; do
  if [ -n "$c" ] && [ -x "$c" ]; then LLD="$c"; break; fi
done
if [ -z "$LLD" ]; then
  say "lld-link not installed: unpacking the distribution package lld-$LLVM_VER"
  (cd "$DL" && apt-get download "lld-$LLVM_VER")
  rm -rf "$DEPS/llvm/lld"
  dpkg -x "$DL"/lld-"$LLVM_VER"_*.deb "$DEPS/llvm/lld"
  LLD="$DEPS/llvm/lld/usr/lib/llvm-$LLVM_VER/bin/lld"
  [ -x "$LLD" ] || die "lld not found in the lld-$LLVM_VER package"
fi
ln -sfn "$LLVM_BIN/clang" "$DEPS/llvm/bin/clang-cl"
ln -sfn "$LLD" "$DEPS/llvm/bin/lld-link"
for t in llvm-rc llvm-mt llvm-lib llvm-dlltool llvm-readobj llvm-ar llvm-ranlib llvm-objdump; do
  ln -sfn "$LLVM_BIN/$t" "$DEPS/llvm/bin/$t"
done
"$DEPS/llvm/bin/lld-link" --version >/dev/null

# --- 2. MSVC CRT + Windows SDK (xwin) ------------------------------------------------------
if [ ! -f "$DEPS/xwin/.stamp-$XWIN_CRT-$XWIN_SDK" ]; then
  fetch "https://github.com/Jake-Shadle/xwin/releases/download/$XWIN_VER/xwin-$XWIN_VER-x86_64-unknown-linux-musl.tar.gz" \
    "xwin-$XWIN_VER.tar.gz" "$XWIN_SHA256"
  rm -rf "$DEPS/xwin-tool" && mkdir -p "$DEPS/xwin-tool"
  tar -xzf "$DL/xwin-$XWIN_VER.tar.gz" -C "$DEPS/xwin-tool" --strip-components=1
  say "xwin: MSVC CRT $XWIN_CRT + Windows SDK $XWIN_SDK (Microsoft license accepted)"
  rm -rf "$DEPS/xwin"
  # xwin verifies every payload against the SHA-256 in Microsoft's signed manifest.
  "$DEPS/xwin-tool/xwin" --accept-license --cache-dir "$DEPS/xwin-cache" \
    --crt-version "$XWIN_CRT" --sdk-version "$XWIN_SDK" --arch x86_64 --variant desktop \
    splat --use-winsysroot-style --preserve-ms-arch-notation --output "$DEPS/xwin"
  rm -rf "$DEPS/xwin-cache"
  touch "$DEPS/xwin/.stamp-$XWIN_CRT-$XWIN_SDK"
fi

# --- 3. obs-deps + Qt6 (buildspec.json, verified by hash) ----------------------------------
DEPS_VER="$(bs dependencies.prebuilt.version)"
QT6_VER="$(bs dependencies.qt6.version)"
if [ ! -f "$DEPS/obs-deps/.stamp-$DEPS_VER" ]; then
  fetch "$(bs dependencies.prebuilt.baseUrl)/$DEPS_VER/windows-deps-$DEPS_VER-x64.zip" \
    "windows-deps-$DEPS_VER-x64.zip" "$(bs dependencies.prebuilt.hashes.windows-x64)"
  rm -rf "$DEPS/obs-deps" && mkdir -p "$DEPS/obs-deps"
  unzip -q "$DL/windows-deps-$DEPS_VER-x64.zip" -d "$DEPS/obs-deps"
  touch "$DEPS/obs-deps/.stamp-$DEPS_VER"
fi
if [ ! -f "$DEPS/obs-deps-qt6/.stamp-$QT6_VER" ]; then
  fetch "$(bs dependencies.qt6.baseUrl)/$QT6_VER/windows-deps-qt6-$QT6_VER-x64.zip" \
    "windows-deps-qt6-$QT6_VER-x64.zip" "$(bs dependencies.qt6.hashes.windows-x64)"
  rm -rf "$DEPS/obs-deps-qt6" && mkdir -p "$DEPS/obs-deps-qt6"
  unzip -q "$DL/windows-deps-qt6-$QT6_VER-x64.zip" -d "$DEPS/obs-deps-qt6"
  touch "$DEPS/obs-deps-qt6/.stamp-$QT6_VER"
fi
grep -q "PACKAGE_VERSION \"$QT_VER\"" "$DEPS/obs-deps-qt6/lib/cmake/Qt6Core/Qt6CoreConfigVersionImpl.cmake" ||
  die "obs-deps Qt6 is not Qt $QT_VER: update QT_VER / QT_HOST_* in $0"

# --- 4. Qt host tools (moc, uic, rcc) of the same Qt version -------------------------------
if [ ! -f "$DEPS/qt-host/.stamp-$QT_VER" ]; then
  rm -rf "$DEPS/qt-host" && mkdir -p "$DEPS/qt-host"
  for a in "${QT_HOST_ARCHIVES[@]}"; do
    set -- $a
    fetch "$QT_HOST_URL$1" "qt-host-$1" "$2"
    # qtbase unpacks as a Qt prefix; the ICU libraries belong in its lib/ (moc's RUNPATH).
    case "$1" in icu-*) out="$DEPS/qt-host/lib" ;; *) out="$DEPS/qt-host" ;; esac
    7z x -y -bd -o"$out" "$DL/qt-host-$1" >/dev/null
  done
  "$DEPS/qt-host/libexec/moc" --version >/dev/null || die "moc from the Qt host archive does not run"
  touch "$DEPS/qt-host/.stamp-$QT_VER"
fi

# --- 5. OBS SDK: headers from the sources, import libraries from the release DLLs ----------
OBS_SRC_VER="$(bs dependencies.obs-studio.version)"
[ "$OBS_SRC_VER" = "$OBS_VER" ] || die "buildspec.json wants OBS $OBS_SRC_VER: update OBS_VER / OBS_BIN_SHA256 in $0"
SDK="$DEPS/obs-sdk"
if [ ! -f "$SDK/.stamp-$OBS_VER" ]; then
  fetch "$(bs dependencies.obs-studio.baseUrl)/$OBS_VER.zip" "obs-studio-$OBS_VER.zip" \
    "$(bs dependencies.obs-studio.hashes.windows-x64)"
  fetch "https://github.com/obsproject/obs-studio/releases/download/$OBS_VER/$OBS_BIN_ZIP" "$OBS_BIN_ZIP" "$OBS_BIN_SHA256"
  rm -rf "$SDK" "$DEPS/obs-src" && mkdir -p "$SDK/include/obs" "$SDK/include/w32-pthreads" "$SDK/lib" "$SDK/bin" "$DEPS/obs-src"
  unzip -q "$DL/obs-studio-$OBS_VER.zip" "obs-studio-$OBS_VER/libobs/*" "obs-studio-$OBS_VER/frontend/api/*" \
    "obs-studio-$OBS_VER/deps/w32-pthreads/*" -d "$DEPS/obs-src"
  src="$DEPS/obs-src/obs-studio-$OBS_VER"
  (cd "$src/libobs" && find . -name '*.h' -o -name '*.hpp' | while read -r h; do
     mkdir -p "$SDK/include/obs/$(dirname "$h")"; cp "$h" "$SDK/include/obs/$h"; done)
  cp "$src/frontend/api/obs-frontend-api.h" "$SDK/include/obs/"
  cp "$src"/deps/w32-pthreads/*.h "$SDK/include/w32-pthreads/"
  # clang-cl (LLVM 18) has no _udiv128 intrinsic: use libobs' portable path there.
  sed -i 's/^#if defined(_MSC_VER) \&\& defined(_M_X64) \&\& (_MSC_VER >= 1920)$/& \&\& !defined(__clang__)/' \
    "$SDK/include/obs/util/util_uint64.h"
  grep -q '!defined(__clang__)' "$SDK/include/obs/util/util_uint64.h" || die "could not patch util/util_uint64.h"
  cat >"$SDK/include/obs/obsconfig.h" <<'EOF'
#pragma once

#define OBS_RELEASE_CANDIDATE 0
#define OBS_BETA 0
EOF
  for m in obs obs-frontend-api w32-pthreads; do
    unzip -q -j -o "$DL/$OBS_BIN_ZIP" "bin/64bit/$m.dll" -d "$SDK/bin"
    # .def from the DLL's export table (exports outside .text are marked DATA), then an
    # import library.
    {
      "$DEPS/llvm/bin/llvm-readobj" --file-headers "$SDK/bin/$m.dll"
      "$DEPS/llvm/bin/llvm-objdump" -h "$SDK/bin/$m.dll"
      "$DEPS/llvm/bin/llvm-readobj" --coff-exports "$SDK/bin/$m.dll"
    } | python3 -I -c '
import re, sys
dll, out = sys.argv[1], sys.argv[2]
txt = sys.stdin.read()
base = int(re.search(r"ImageBase: (0x[0-9A-Fa-f]+)", txt).group(1), 16)
size, vma = re.search(r"\s\.text\s+([0-9a-f]+)\s+([0-9a-f]+)", txt).groups()
lo = int(vma, 16) - base
hi = lo + int(size, 16)
with open(out, "w") as f:
    f.write("LIBRARY %s\nEXPORTS\n" % dll)
    for name, rva in re.findall(r"Name: (\S+)\s+RVA: (0x[0-9A-Fa-f]+)", txt):
        f.write("  %s%s\n" % (name, "" if lo <= int(rva, 16) < hi else " DATA"))
' "$m.dll" "$SDK/lib/$m.def"
    "$DEPS/llvm/bin/llvm-dlltool" -m i386:x86-64 -d "$SDK/lib/$m.def" -l "$SDK/lib/$m.lib" -D "$m.dll"
  done
  mkdir -p "$SDK/lib/cmake/libobs" "$SDK/lib/cmake/obs-frontend-api"
  cat >"$SDK/lib/cmake/libobs/libobsConfig.cmake" <<EOF
# Generated by scripts/deps-windows.sh: OBS $OBS_VER headers + import libraries.
set(libobs_VERSION $OBS_VER)
get_filename_component(_obs_sdk "\${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)
if(NOT TARGET OBS::w32-pthreads)
  add_library(OBS::w32-pthreads SHARED IMPORTED)
  set_target_properties(OBS::w32-pthreads PROPERTIES
    IMPORTED_IMPLIB "\${_obs_sdk}/lib/w32-pthreads.lib"
    IMPORTED_LOCATION "\${_obs_sdk}/bin/w32-pthreads.dll"
    INTERFACE_INCLUDE_DIRECTORIES "\${_obs_sdk}/include/w32-pthreads")
endif()
if(NOT TARGET OBS::libobs)
  add_library(OBS::libobs SHARED IMPORTED)
  set_target_properties(OBS::libobs PROPERTIES
    IMPORTED_IMPLIB "\${_obs_sdk}/lib/obs.lib"
    IMPORTED_LOCATION "\${_obs_sdk}/bin/obs.dll"
    INTERFACE_INCLUDE_DIRECTORIES "\${_obs_sdk}/include/obs;$DEPS/obs-deps/include"
    INTERFACE_COMPILE_DEFINITIONS "HAVE_OBSCONFIG_H"
    INTERFACE_COMPILE_FEATURES "cxx_std_17"
    INTERFACE_LINK_LIBRARIES "OBS::w32-pthreads")
endif()
set(libobs_FOUND TRUE)
EOF
  echo "set(PACKAGE_VERSION $OBS_VER)
set(PACKAGE_VERSION_COMPATIBLE TRUE)" >"$SDK/lib/cmake/libobs/libobsConfigVersion.cmake"
  cat >"$SDK/lib/cmake/obs-frontend-api/obs-frontend-apiConfig.cmake" <<EOF
# Generated by scripts/deps-windows.sh: OBS $OBS_VER obs-frontend-api import library.
get_filename_component(_obs_sdk "\${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)
include("\${_obs_sdk}/lib/cmake/libobs/libobsConfig.cmake")
if(NOT TARGET OBS::obs-frontend-api)
  add_library(OBS::obs-frontend-api SHARED IMPORTED)
  set_target_properties(OBS::obs-frontend-api PROPERTIES
    IMPORTED_IMPLIB "\${_obs_sdk}/lib/obs-frontend-api.lib"
    IMPORTED_LOCATION "\${_obs_sdk}/bin/obs-frontend-api.dll"
    INTERFACE_INCLUDE_DIRECTORIES "\${_obs_sdk}/include/obs"
    INTERFACE_LINK_LIBRARIES "OBS::libobs")
endif()
set(obs-frontend-api_FOUND TRUE)
EOF
  echo "set(PACKAGE_VERSION $OBS_VER)
set(PACKAGE_VERSION_COMPATIBLE TRUE)" >"$SDK/lib/cmake/obs-frontend-api/obs-frontend-apiConfigVersion.cmake"
  rm -rf "$DEPS/obs-src"
  touch "$SDK/.stamp-$OBS_VER"
fi

say "Windows dependencies ready in $DEPS"
