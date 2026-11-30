#!/usr/bin/env bash
# Stage the LOC owner wrapper and dependency-free session protocol.
set -euo pipefail
here=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
test -f bsd/conf/files
install -m 0644 "$here/hakios.loc.c" bsd/dev/hakios.loc.c
install -m 0644 "$here/hakios.loc.h" bsd/sys/hakios.loc.h
install -m 0644 "$here/sweet_loc_protocol.h" bsd/sys/sweet_loc_protocol.h
