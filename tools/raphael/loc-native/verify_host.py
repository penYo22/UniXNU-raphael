#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Local POSIX host verification; no device, SSH, route or network operations."""
from datetime import datetime, timezone
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys

HERE = Path(__file__).resolve().parent


def sha(raw):
    return hashlib.sha256(raw).hexdigest()


def need(ok, reason):
    if not ok:
        raise RuntimeError(reason)


def input_map():
    result = {}
    for p in sorted(HERE.iterdir()):
        if p.is_file() and not p.name.startswith('.'):
            result[p.name] = {'bytes': p.stat().st_size, 'sha256': sha(p.read_bytes())}
    for name in ('hakios.loc.c', 'sweet_loc_protocol.h'):
        p = HERE.parents[2] / 'xnu/patches-11215' / name
        result['kernel/' + name] = {'bytes': p.stat().st_size, 'sha256': sha(p.read_bytes())}
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--sanitize', action='store_true', help='Compatibility flag: sanitizer suite is always included')
    parser.add_argument('--output', type=Path, default=Path('out/loc-native-host'))
    args = parser.parse_args()
    need(sys.platform in ('linux', 'darwin'), 'POSIX host required')
    output = args.output.absolute()
    need(not output.exists() and not output.is_symlink(), 'Exclusive new output directory required')
    output.mkdir(parents=True, exist_ok=False)
    before = input_map()
    report = {'schema_version': 1, 'status': 'started', 'synthetic': True, 'device_operations': False,
              'network_operations': False, 'apple_sdk_used': False, 'ios_target_compiled': False,
              'sources': before, 'steps': []}
    env = {**os.environ, 'ASAN_OPTIONS': ('detect_leaks=0' if sys.platform == 'darwin' else 'detect_leaks=1') + ':abort_on_error=1',
           'UBSAN_OPTIONS': 'halt_on_error=1:print_stacktrace=1', 'PYTHONDONTWRITEBYTECODE': '1'}

    def run(name, command, expected=0):
        log_out, log_err = output / (name + '.stdout'), output / (name + '.stderr')
        with log_out.open('xb') as out, log_err.open('xb') as err:
            result = subprocess.run([str(x) for x in command], cwd=output, stdin=subprocess.DEVNULL,
                                    stdout=out, stderr=err, env=env, timeout=90, check=False)
        row = {'name': name, 'argv': [str(x) for x in command], 'returncode': result.returncode,
               'expected': expected}
        for label, path in (('stdout', log_out), ('stderr', log_err)):
            raw = path.read_bytes()
            need(len(raw) <= 1048576, name + ' output limit')
            row[label] = {'bytes': len(raw), 'sha256': sha(raw), 'name': path.name}
        report['steps'].append(row)
        need(result.returncode == expected, name + ' failed')
        return log_out.read_bytes(), log_err.read_bytes()

    try:
        run('sysctl-contract', [sys.executable, HERE / 'test_sysctl_contract.py'])
        run('ios-import-audit', [sys.executable, HERE / 'test_ios_imports.py'])
        current = json.loads((HERE / 'source-current.json').read_text(encoding='utf-8'))
        need(sha((HERE / 'source-provenance.json').read_bytes()) == current['original_provenance_sha256'],
             'Historical source provenance changed')
        copied = current['sources']
        for row in copied:
            need(before[row['name']] == {'bytes': row['bytes'], 'sha256': row['sha256']}, 'Reviewed LOC source changed')
        for label, compiler, extra in (
            ('clang-sanitized', 'clang', ['-O1', '-g', '-fsanitize=address,undefined', '-fno-omit-frame-pointer']),
            ('gcc-optimized', 'cc', ['-O2']),
        ):
            cc = shutil.which(compiler)
            need(cc is not None, compiler + ' unavailable')
            common = [cc, '-DLOC_CLI_HOST_TEST=1', '-D_DARWIN_C_SOURCE=1', '-D_POSIX_C_SOURCE=200809L', '-std=c11', '-Wall', '-Wextra', '-Werror', '-pedantic', *extra]
            core = output / (label + '-core')
            run(label + '-core-build', [*common, HERE / 'loc_native.c', HERE / 'loc_darwin.c',
                                       HERE / 'test_loc_native.c', '-o', core])
            run(label + '-core-run', [core])
            cli = output / (label + '-cli-tests')
            run(label + '-cli-build', [*common, HERE / 'loc_native.c', HERE / 'loc_darwin.c',
                                      HERE / 'test_loc_cli.c', '-o', cli])
            run(label + '-cli-run', [cli])
        stub = output / 'host-cli-stub'
        run('host-cli-build', ['clang', '-DLOC_CLI_HOST_TEST=1', '-D_DARWIN_C_SOURCE=1', '-D_POSIX_C_SOURCE=200809L', '-std=c11', '-Wall', '-Wextra',
                               '-Werror', '-pedantic', '-O2', HERE / 'loc_native.c', HERE / 'loc_darwin.c',
                               HERE / 'loc_cli.c', '-o', stub])
        run('cli-help', [stub, '--help'])
        default_before = sorted(p.name for p in output.iterdir())
        raw, err = run('cli-read-only-host-unsupported', [stub], expected=1)
        need(not raw and (b'status error=' in err or b'root required' in err), 'Host default mode did not fail read-only as expected')
        added = sorted(set(p.name for p in output.iterdir()) - set(default_before))
        need(added == ['cli-read-only-host-unsupported.stderr', 'cli-read-only-host-unsupported.stdout'],
             'Default host CLI created an unexpected file')
        run('cli-invalid-no-start', [stub, '--start', '301'], expected=2)
        if sys.platform == 'linux':
            trap = output / 'default-write-trap.c'
            trap.write_text('#include <unistd.h>\nint __wrap_open(const char *p, int f, ...) '
                            '{(void)p;(void)f;_exit(98);}\n'
                            'int __wrap_ln_darwin_open(void *a, void *b) {(void)a;(void)b;_exit(99);}\n')
            guarded = output / 'host-cli-default-trapped'
            run('default-trap-build', ['clang', '-std=c11', '-O2', HERE / 'loc_native.c', HERE / 'loc_darwin.c',
                                       HERE / 'loc_cli.c', trap, '-Wl,--wrap=open', '-Wl,--wrap=ln_darwin_open',
                                       '-o', guarded])
            run('default-no-lock-no-create', [guarded], expected=1)
        need(before == input_map(), 'Inputs changed during verification')
        report.update(status='host_tests_verified', sources_unchanged=True)
    except Exception as error:
        report.update(status='failed_or_incomplete', error=repr(error), sources_unchanged=before == input_map())
    report['completed_utc'] = datetime.now(timezone.utc).isoformat()
    with (output / 'receipt.json').open('x', encoding='utf-8') as stream:
        json.dump(report, stream, indent=2, sort_keys=True)
        stream.write('\n')
    print(json.dumps({'status': report['status'], 'receipt': str(output / 'receipt.json'),
                      'steps': len(report['steps'])}))
    return 0 if report['status'] == 'host_tests_verified' else 1


if __name__ == '__main__':
    raise SystemExit(main())
