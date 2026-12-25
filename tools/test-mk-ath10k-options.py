#!/usr/bin/env python3
"""Check the standard-library FreeBSD option-header scanner used by mk-ath10k."""

import importlib.util
from pathlib import Path
import tempfile


SCRIPT = Path(__file__).with_name('mk-ath10k.py')
SPEC = importlib.util.spec_from_file_location('mk_ath10k', SCRIPT)
MODULE = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(MODULE)


def main():
    with tempfile.TemporaryDirectory(prefix='ath10k-option-headers-') as temporary:
        root = Path(temporary)
        (root / 'plain.c').write_text('include "opt_one.h" and opt_two.h\n', encoding='ascii')
        (root / 'nested').mkdir()
        (root / 'nested' / 'split.h').write_text('x' * 38 + 'opt_chunked_name.h', encoding='ascii')
        (root / 'nested' / 'binary.dat').write_bytes(b'opt_hidden.h\0' + b'x' * 100)
        found = MODULE.option_headers(root, chunk_size=16)
        expected = {'opt_one.h', 'opt_two.h', 'opt_chunked_name.h'}
        assert found == expected, (found, expected)
    print('mk-ath10k option-header scan: PASS')


if __name__ == '__main__':
    main()
