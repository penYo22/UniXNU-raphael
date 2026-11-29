#!/bin/sh
set -eu
here=$(cd "$(dirname "$0")" && pwd)
out=${1:?output path required}
obj=$(mktemp)
trap 'rm -f "$obj"' EXIT
clang -target arm64-apple-ios18.0 -Wall -Wextra -Werror -Os -ffreestanding -c "$here/en0-service.c" -o "$obj"
ld64.lld -arch arm64 -platform_version ios 18.0 18.0 -adhoc_codesign "$obj" "$here/system.tbd" -o "$out"
