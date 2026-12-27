#!/usr/bin/env bash
set -euo pipefail
here=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
test -f bsd/conf/files
test -d bsd/dev
install -m 0644 "$here/raphael_imx586.h" bsd/dev/
