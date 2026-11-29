#!/bin/sh
set -eu
here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
out=${1:?output path required}
obj=$(mktemp)
trap 'rm -f "$obj"' EXIT
if command -v xcrun >/dev/null 2>&1; then
    set -- -isysroot "$(xcrun --sdk iphoneos --show-sdk-path)"
else
    set --
fi
"${CLANG:-clang}" "$@" -target arm64-apple-ios18.0 -Wall -Wextra -Werror -Os -ffreestanding \
    -c "$here/network-order.c" -o "$obj"
if [ -n "${LD:-}" ]; then
    linker=$LD
elif command -v xcrun >/dev/null 2>&1; then
    linker=$(xcrun --find ld)
else
    linker=ld64.lld
fi
"$linker" -arch arm64 -platform_version ios 18.0 18.0 -adhoc_codesign \
    "$obj" "$here/system.tbd" -o "$out"
