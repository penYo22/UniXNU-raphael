#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Exercise the production iOS import audit using actual Apple Clang output.

Fixture: run 48109220435, commit 061c4d4b17a996d6c51a05b778f609eab8425319,
loc-native.build/imports.stdout SHA256
 ec516e6d5b661a16c56dd063df2f202a0e8abd79fea09f9c58a6277d50f92af3.
No SDK, device, signing, network or hardware behavior is simulated as success.
"""
import hashlib
from build_ios import audit_imports

ACTUAL = '''___chkstk_darwin
___error
___stack_chk_fail
___stack_chk_guard
___stderrp
___stdoutp
___udivti3
_bzero
_close
_fchmod
_fflush
_flock
_fprintf
_fputs
_fstat
_fsync
_geteuid
_mach_absolute_time
_mach_timebase_info
_memcmp
_memcpy
_nanosleep
_open
_printf
_sigaction
_sigprocmask
_strcmp
_strlen
_sysctlbyname
_vsnprintf
_write
'''


def rejected(text, reason):
    try:
        audit_imports(text)
    except RuntimeError as error:
        assert reason in str(error), str(error)
    else:
        raise AssertionError('invalid imports accepted')


def main():
    assert hashlib.sha256(ACTUAL.encode()).hexdigest() == 'ec516e6d5b661a16c56dd063df2f202a0e8abd79fea09f9c58a6277d50f92af3'
    imports = audit_imports(ACTUAL)
    assert len(imports) == 31
    assert {'___chkstk_darwin', '___udivti3', '_bzero'} <= set(imports)
    for symbol in ('_system', '_execve', '_fork', '_socket', '_dlopen',
                   '___chkstk_fake', '___udivti4', '_bzero_s'):
        rejected(ACTUAL + symbol + '\n', 'Unexpected imports:')
    for symbol in ('_sysctlbyname', '_mach_absolute_time', '_mach_timebase_info', '_flock'):
        rejected(ACTUAL.replace(symbol + '\n', ''), 'Real Darwin glue imports missing')
    rejected('', 'Real Darwin glue imports missing')
    print('PASS real Apple import fixture: 31 symbols; 8 foreign imports, 4 missing Darwin imports and empty audit rejected')


if __name__ == '__main__':
    main()
