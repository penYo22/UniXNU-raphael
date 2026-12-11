#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Build and audit one arm64/iOS18 CLI using the installed real iPhoneOS SDK.

No network, device, SSH or deployment. A relative output is relative to the
caller's cwd. Existing output or sidecar directories are never overwritten.
Only a completed build gets manifest.json; failed builds retain failure.json.
"""
from datetime import datetime, timezone
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import sys

HERE = Path(__file__).resolve().parent
MAX_LOG = 1024 * 1024
ALLOWED_IMPORTS = {
    # Apple Clang emits these libSystem/compiler-runtime helpers for the fixed
    # stack frame, uint128 timebase division and zero initialization respectively.
    '___chkstk_darwin', '___udivti3', '_bzero',
    '___error', '___stack_chk_fail', '___stack_chk_guard', '___stderrp', '___stdoutp',
    '_close', '_fflush', '_fchmod', '_flock', '_fprintf', '_fputs', '_fstat', '_fstat$INODE64',
    '_fsync', '_geteuid', '_mach_absolute_time', '_mach_timebase_info', '_memcmp', '_memcpy',
    '_memset', '_nanosleep', '_open', '_printf', '_sigaction', '_sigaddset', '_sigemptyset',
    '_sigprocmask', '_strcmp', '_strlen', '_sysctlbyname', '_vsnprintf', '_write',
    'dyld_stub_binder', '_dyld_stub_binder', '___memcpy_chk', '___memset_chk', '___vsnprintf_chk',
}


def need(ok, reason):
    if not ok:
        raise RuntimeError(reason)


def sha(raw):
    return hashlib.sha256(raw).hexdigest()


def utc():
    return datetime.now(timezone.utc).isoformat()


def write_json(path, value):
    with path.open('x', encoding='utf-8', newline='\n') as stream:
        json.dump(value, stream, indent=2, sort_keys=True)
        stream.write('\n')
        stream.flush()
        os.fsync(stream.fileno())


def audit_imports(undefined):
    imports = sorted({line.split()[-1] for line in undefined.splitlines() if line.strip()})
    need(set(imports) <= ALLOWED_IMPORTS,
         'Unexpected imports: ' + repr(sorted(set(imports) - ALLOWED_IMPORTS)))
    need({'_sysctlbyname', '_mach_absolute_time', '_mach_timebase_info', '_flock'} <= set(imports),
         'Real Darwin glue imports missing')
    return imports


def sources():
    rows = {}
    for path in sorted(HERE.iterdir()):
        if not path.is_file() or path.name.startswith('.'):
            continue
        need(not path.is_symlink(), 'Source symlink refused')
        raw = path.read_bytes()
        need(0 < len(raw) < 1048576, 'Source file size outside limit')
        rows[path.name] = {'bytes': len(raw), 'sha256': sha(raw)}
    return rows


def main():
    need(len(sys.argv) == 2, 'usage: build_ios.py OUTPUT_BINARY')
    output = Path(sys.argv[1]).absolute()
    need(not output.is_symlink() and not output.exists(), 'Refuse existing executable')
    logs = output.with_name(output.name + '.build')
    need(not logs.exists() and not logs.is_symlink(), 'Refuse existing sidecar directory')
    output.parent.mkdir(parents=True, exist_ok=True)
    logs.mkdir(exist_ok=False)
    report = {'schema_version': 1, 'status': 'started', 'created_utc': utc(),
              'output': str(output), 'device_operations': False, 'network_operations': False,
              'apple_provider_implemented': False, 'commands': [], 'sources': sources()}

    def run(label, argv, timeout=120):
        stdout, stderr = logs / (label + '.stdout'), logs / (label + '.stderr')
        row = {'label': label, 'argv': [str(x) for x in argv], 'started_utc': utc()}
        report['commands'].append(row)
        with stdout.open('xb') as out_stream, stderr.open('xb') as err_stream:
            result = subprocess.run(row['argv'], stdin=subprocess.DEVNULL, stdout=out_stream,
                                    stderr=err_stream, timeout=timeout, check=False)
        row.update(returncode=result.returncode, completed_utc=utc())
        raw, err = stdout.read_bytes(), stderr.read_bytes()
        need(len(raw) <= MAX_LOG and len(err) <= MAX_LOG, label + ' log limit')
        row.update(stdout={'name': stdout.name, 'bytes': len(raw), 'sha256': sha(raw)},
                   stderr={'name': stderr.name, 'bytes': len(err), 'sha256': sha(err)})
        need(result.returncode == 0, label + ' failed')
        return raw.decode('utf-8', 'strict'), err.decode('utf-8', 'strict')

    try:
        need(sys.platform == 'darwin', 'Real macOS + installed iPhoneOS SDK required')
        origin = json.loads((HERE / 'source-current.json').read_text(encoding='utf-8'))
        need(sha((HERE / 'source-provenance.json').read_bytes()) == origin['original_provenance_sha256'],
             'Historical source provenance changed')
        for row in origin['sources']:
            need(report['sources'][row['name']] == {'bytes': row['bytes'], 'sha256': row['sha256']},
                 'Reviewed LOC source changed: ' + row['name'])
        sdk, _ = run('sdk-path', ['xcrun', '--sdk', 'iphoneos', '--show-sdk-path'])
        sdk = sdk.strip()
        need(Path(sdk).is_dir(), 'Actual iPhoneOS SDK directory missing')
        sdk_version, _ = run('sdk-version', ['xcrun', '--sdk', 'iphoneos', '--show-sdk-version'])
        sdk_build, _ = run('sdk-build', ['xcrun', '--sdk', 'iphoneos', '--show-sdk-build-version'])
        compiler, _ = run('compiler-path', ['xcrun', '--sdk', 'iphoneos', '--find', 'clang'])
        compiler = compiler.strip()
        need(Path(compiler).is_file(), 'SDK compiler missing')
        compiler_version, _ = run('compiler-version', [compiler, '--version'])
        run('xcode-version', ['xcodebuild', '-version'])
        run('os-version', ['sw_vers'])
        command = [compiler, '-target', 'arm64-apple-ios18.0', '-isysroot', sdk,
                   '-D_DARWIN_C_SOURCE=1', '-std=c11', '-Wall', '-Wextra', '-Werror', '-pedantic', '-Os', '-fno-common',
                   str(HERE / 'loc_native.c'), str(HERE / 'loc_darwin.c'), str(HERE / 'loc_cli.c'),
                   '-Wl,-fatal_warnings', '-o', str(output)]
        run('compile-link', command)
        run('adhoc-sign', ['codesign', '--force', '--sign', '-', '--timestamp=none', str(output)])
        run('signature-verify', ['codesign', '--verify', '--strict', '--verbose=2', str(output)])
        sign_out, sign_err = run('signature-details', ['codesign', '--display', '--verbose=4', str(output)])
        need('Signature=adhoc' in sign_out + sign_err, 'Ad-hoc signature not observed')
        arch, _ = run('architectures', ['xcrun', 'lipo', '-archs', str(output)])
        need(arch.strip() == 'arm64', 'Unexpected architecture')
        header, _ = run('macho-header', ['xcrun', 'otool', '-hv', str(output)])
        need('ARM64' in header and 'EXECUTE' in header, 'Not an arm64 MH_EXECUTE')
        loads, _ = run('load-commands', ['xcrun', 'otool', '-l', str(output)])
        need('LC_CODE_SIGNATURE' in loads and 'LC_BUILD_VERSION' in loads, 'Missing signed build load commands')
        build_command = re.search(r'cmd LC_BUILD_VERSION\n(.*?)(?=\nLoad command|\Z)', loads, re.S)
        need(build_command and re.search(r'\bplatform\s+(?:2|IOS)\b', build_command[1]) and
             re.search(r'\bminos\s+18\.0\b', build_command[1]), 'Wrong iOS minimum version/platform')
        dependencies, _ = run('dependencies', ['xcrun', 'otool', '-L', str(output)])
        dylibs = [line.strip().split(' (', 1)[0] for line in dependencies.splitlines()[1:] if line.strip()]
        need(dylibs == ['/usr/lib/libSystem.B.dylib'], 'Unexpected dynamic library dependency')
        undefined, _ = run('imports', ['xcrun', 'nm', '-u', str(output)])
        imports = audit_imports(undefined)
        write_json(logs / 'imports.json', {'imports': imports, 'allowed': sorted(ALLOWED_IMPORTS)})
        need(report['sources'] == sources(), 'Sources changed while building')
        raw = output.read_bytes()
        need(0 < len(raw) < 4 * 1024 * 1024, 'Executable size outside bound')
        report.update(status='ios_cli_build_verified', completed_utc=utc(),
                      sdk={'path': sdk, 'version': sdk_version.strip(), 'build': sdk_build.strip()},
                      compiler=compiler_version.strip(), binary={'bytes': len(raw), 'sha256': sha(raw)},
                      imports=imports, adhoc_signature_verified=True, ios_target_compiled=True,
                      darwin_sysctl_glue_exercised=False, hardware_tested=False,
                      sources_unchanged=True)
        write_json(logs / 'manifest.json', report)
    except Exception as error:
        report.update(status='failed_or_incomplete', completed_utc=utc(), error=repr(error))
        write_json(logs / 'failure.json', report)
        print(json.dumps({'status': report['status'], 'failure': str(logs / 'failure.json')}))
        return 1
    print(json.dumps({'status': report['status'], 'binary': str(output),
                      'manifest': str(logs / 'manifest.json'), 'sha256': report['binary']['sha256']}))
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
