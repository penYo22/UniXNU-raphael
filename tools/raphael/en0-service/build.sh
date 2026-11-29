#!/bin/sh
set -eu
here=$(cd "$(dirname "$0")" && pwd)
out=${1:?output path required}
obj=$(mktemp)
trap 'rm -f "$obj"' EXIT
"${CLANG:-clang}" -target arm64-apple-ios18.0 -Wall -Wextra -Werror -Os -ffreestanding -c "$here/en0-service.c" -o "$obj"
set -- -arch arm64 -platform_version ios 18.0 18.0 -adhoc_codesign "$obj" "$here/system.tbd" -o "$out"
if [ -n "${LLD:-}" ]; then
    "$LLD" -flavor darwin "$@"
else
    ld64.lld "$@"
fi
