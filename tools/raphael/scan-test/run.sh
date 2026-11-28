#!/bin/sh
# Build the production ioctl handler with host stubs, not a second implementation.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
src="$here/../../../xnu/patches-11215"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
mkdir -p "$tmp/kern" "$tmp/libkern" "$tmp/sys"
for h in kern/kalloc kern/locks libkern/libkern sys/errno sys/kern_event sys/kernel \
    sys/proc sys/hakios.input sys/hakios.net sys/sockio sys/systm; do
    touch "$tmp/$h.h"
done
ln -s "$src/hakios.sta.h" "$tmp/sys/hakios.sta.h"
"${CC:-cc}" -std=gnu11 -Wall -Werror -I"$tmp" -I"$src" "$here/test_scan.c" -o "$tmp/test_scan"
"$tmp/test_scan"
