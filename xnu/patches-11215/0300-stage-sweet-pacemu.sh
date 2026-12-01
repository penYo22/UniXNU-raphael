#!/usr/bin/env bash
# Stage the dependency-free PAC decoder/executor used by patch 0300 and host tests.
set -euo pipefail
here=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
test -f osfmk/arm64/sleh.c
install -m 0644 "$here/sweet_pacemu.h" osfmk/arm64/sweet_pacemu.h
