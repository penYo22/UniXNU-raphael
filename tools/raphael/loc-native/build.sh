#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause
set -eu
here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
if [ "$#" -ne 1 ]; then
    echo 'usage: sh build.sh OUTPUT_BINARY (relative to caller working directory)' >&2
    exit 2
fi
exec python3 "$here/build_ios.py" "$1"
