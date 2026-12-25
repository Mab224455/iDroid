#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later

# Builds the Dopamine compatibility shim (guest/dopamine): libjailbreak.dylib and libroot.dylib
# (one source, two install names) and jbctl, arm64e, into build/dopamine.
#
# The sources are freestanding C: they include no libc headers, so the same files build on a
# Mac with xcrun and on a Linux host with the NDK's clang and ld64.lld. The dylibs are linked
# with -undefined dynamic_lookup: libSystem's symbols resolve at load time in the guest.
set -eu
cd "$(dirname "$0")/.."
O=build/dopamine
mkdir -p "$O"

# The iOS SDK is not needed (the sources are freestanding and the links use the two .tbd
# stubs beside them); a Mac's xcrun is preferred where it is there, and the NDK otherwise.
if command -v xcrun >/dev/null 2>&1 && xcrun --sdk iphoneos --show-sdk-path >/dev/null 2>&1; then
  CC="xcrun -sdk iphoneos clang -arch arm64e -miphoneos-version-min=27.0"
  LINK="xcrun -sdk iphoneos clang -arch arm64e -miphoneos-version-min=27.0"
  SIGN="codesign -f -s -"
else
  NDK="${ANDROID_NDK:-}"
  # The newest NDK installed under the SDK, unless one was named.
  if [ -z "$NDK" ] || [ ! -d "$NDK" ]; then
    NDK="$(ls -d "${ANDROID_HOME:-$HOME/android-sdk}"/ndk/* 2>/dev/null | sort -V | tail -1)"
  fi
  B="$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin"
  [ -x "$B/clang" ] || { echo "build-dopamine.sh: no clang in $B (set ANDROID_NDK)" >&2; exit 1; }
  CC="$B/clang --target=arm64e-apple-ios27.0"
  LINK="$B/ld64.lld"
  SIGN=":"
fi

CFLAGS="-O2 -ffreestanding -fno-stack-protector -fPIC -Wall -Wextra"

$CC $CFLAGS -c guest/dopamine/libjailbreak.c -o "$O/libjailbreak.o"
$CC $CFLAGS -c guest/dopamine/jbctl.c -o "$O/jbctl.o"

# One source, two install names: libjailbreak.dylib and libroot.dylib are the same API.
for name in libjailbreak libroot; do
  $LINK -arch arm64e -platform_version ios 27.0 27.0 -dylib \
    -install_name "/var/jb/usr/lib/$name.dylib" -adhoc_codesign \
    -o "$O/$name.dylib" "$O/libjailbreak.o" guest/dopamine/libSystem.tbd
  $SIGN "$O/$name.dylib"
done

$LINK -arch arm64e -platform_version ios 27.0 27.0 -e _main -adhoc_codesign \
  -o "$O/jbctl" "$O/jbctl.o" guest/dopamine/libSystem.tbd guest/dopamine/libjailbreak.tbd
$SIGN "$O/jbctl"

ls -l "$O/libjailbreak.dylib" "$O/libroot.dylib" "$O/jbctl"
