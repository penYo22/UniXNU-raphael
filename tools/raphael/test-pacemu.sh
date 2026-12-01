#!/usr/bin/env bash
set -euo pipefail
root=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
out=$(mktemp "${TMPDIR:-/tmp}/sweet-pacemu.XXXXXX")
trap 'rm -f "$out"' EXIT
${CC:-cc} -std=c11 -Wall -Wextra -Werror \
	-I"$root/xnu/patches-11215" \
	"$root/tools/raphael/pacemu-test.c" -o "$out"
"$out"
