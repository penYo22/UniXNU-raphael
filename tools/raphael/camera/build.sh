#!/bin/sh
set -eu
here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
out=${1:?provide a new output directory}
sdk=${SDKROOT:-}
if [ -z "$sdk" ] && command -v xcrun >/dev/null 2>&1; then sdk=$(xcrun --sdk iphoneos --show-sdk-path); fi
test -f "$sdk/usr/lib/libSystem.tbd" || { echo 'Set SDKROOT to an iPhoneOS SDK.' >&2; exit 2; }
linker=${LD:-}
if [ -z "$linker" ] && command -v xcrun >/dev/null 2>&1; then linker=$(xcrun --find ld); fi
mkdir "$out"
"${CLANG:-clang}" -isysroot "$sdk" -target arm64-apple-ios18.0 -Os -Wall -Wextra -Werror \
    -c "$here/check.m" -o "$out/check.o"
"${linker:-ld64.lld}" -arch arm64 -platform_version ios 18.0 18.0 -syslibroot "$sdk" \
    -adhoc_codesign -undefined error -dead_strip -fatal_warnings "$out/check.o" -lobjc -lSystem -o "$out/camera-check"
"${CLANG:-clang}" -isysroot "$sdk" -target arm64-apple-ios18.0 -O2 -Wall -Wextra -Werror \
    -c "$here/raw10.c" -o "$out/raw10.o"
"${linker:-ld64.lld}" -arch arm64 -platform_version ios 18.0 18.0 -syslibroot "$sdk" \
    -adhoc_codesign -undefined error -dead_strip -fatal_warnings "$out/raw10.o" -lSystem -o "$out/camera-raw10"
