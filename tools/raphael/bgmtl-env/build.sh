#!/bin/sh
# Build bgmtl-env.dylib in WSL/Linux (clang + ld64.lld, no Apple SDK), mark it arm64e like the Chlorophyll dylibs
# (CPU subtype 0x80000002; the image has no imports and no fixups, so the pointer format does not matter) and sign it
# ad hoc with the project's platform signer (ldid on Linux).
set -eu
CC=${CC:-clang}
LD64=${LD64:-ld64.lld}
NM=${NM:-llvm-nm}
OBJDUMP=${OBJDUMP:-llvm-objdump}
for tool in "$CC" "$LD64" "$NM" "$OBJDUMP" python3; do
	command -v "$tool" >/dev/null 2>&1 || { echo "missing build tool: $tool" >&2; exit 1; }
done
cd "$(dirname "$0")"
O=$(mktemp -d); trap 'rm -rf "$O"' EXIT
"$CC" -target arm64-apple-ios18.0 -O2 -fno-stack-protector -ffreestanding -fno-builtin -c bgmtl_env.c -o "$O/e.o"
"$LD64" -dylib -arch arm64 -platform_version ios 18.0 18.0 -fixup_chains -init_offsets \
	-install_name /usr/local/lib/bgmtl/bgmtl-env.dylib -o bgmtl-env.dylib "$O/e.o"
undefined=$("$NM" -u bgmtl-env.dylib)
if [ -n "$undefined" ]; then echo "imports present: refusing" >&2; exit 1; fi
fixups=$("$OBJDUMP" --macho --chained-fixups bgmtl-env.dylib)
if printf '%s\n' "$fixups" | grep -q -e page_start -e pointer_format; then
	echo "fixups present: refusing" >&2; exit 1
fi
python3 - bgmtl-env.dylib <<'PY'
import struct, sys
p = sys.argv[1]; b = bytearray(open(p, 'rb').read())
magic, cpu, sub = struct.unpack_from('<IiI', b, 0)
assert magic == 0xfeedfacf and cpu == 0x100000c, 'not an arm64 Mach-O'
struct.pack_into('<I', b, 8, 0x80000002)
open(p, 'wb').write(b)
print('cpusubtype %#x -> 0x80000002' % sub)
PY
python3 -I - <<'PY'
from pathlib import Path
import sys
sys.path.insert(0, str(Path('../../renegade').resolve()))
import renegade_platform as platform
platform.adhoc_sign('bgmtl-env.dylib', ident='bgmtl-env.dylib')
platform.verify_signature('bgmtl-env.dylib')
PY
sha256sum bgmtl-env.dylib
