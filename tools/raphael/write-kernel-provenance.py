#!/usr/bin/env python3
"""Record source/toolchain inputs and actual kernel-build outputs, without SDK files."""
import argparse
from datetime import datetime, timezone
import hashlib
import json
import os
from pathlib import Path
import subprocess

ROOT = Path(__file__).resolve().parents[2]
RECORD = ROOT / 'out/build-provenance.json'
GPU_SOURCES = (
    'bsd/dev/sweet_a630.c',
    'iokit/Kernel/arm/SweetAdreno.cpp',
    'iokit/Kernel/arm/SweetAdrenoABI.h',
    'iokit/Kernel/arm/SweetFramebuffer.cpp',
    'iokit/Kernel/arm/NativeAdrenoHandleIndex.h',
    'iokit/Kernel/arm/NativeLatchSchedule.h',
    'bsd/dev/sweet_fb.c',
    'bsd/sys/sweet_fb_stats.h',
)


def command(*argv, cwd=ROOT):
    result = subprocess.run(argv, cwd=cwd, capture_output=True, text=True,
                            check=True, timeout=60)
    if len(result.stdout) > 32768:
        raise RuntimeError('Unexpected metadata output size')
    return result.stdout.strip()


def digest(path):
    sha = hashlib.sha256()
    size = 0
    with path.open('rb') as stream:
        while block := stream.read(1024 * 1024):
            sha.update(block)
            size += len(block)
    return {'bytes': size, 'sha256': sha.hexdigest()}


def save(record):
    RECORD.parent.mkdir(exist_ok=True)
    record['updated_utc'] = datetime.now(timezone.utc).isoformat()
    # A failed/incomplete build still has a receipt, but never a success claim.
    with RECORD.open('w', encoding='utf-8', newline='\n') as stream:
        json.dump(record, stream, indent=2, sort_keys=True)
        stream.write('\n')
        stream.flush()
        os.fsync(stream.fileno())


def capture():
    commit = command('git', 'rev-parse', 'HEAD')
    if commit != os.environ['GITHUB_SHA']:
        raise RuntimeError('Workflow/source commit mismatch')
    command('git', 'diff', '--exit-code', 'HEAD', '--')
    dxb = ROOT / 'dxb'
    dxb_commit = command('git', 'rev-parse', 'HEAD', cwd=dxb)
    if dxb_commit != os.environ['DXB_SHA']:
        raise RuntimeError('Build script/source commit mismatch')
    inputs = sorted(p for p in (ROOT / 'xnu/patches-11215').rglob('*') if p.is_file())
    inputs += [Path(__file__).resolve(), ROOT / '.github/workflows/xnu.yml', ROOT / 'tools/mk-ath10k.py']
    record = {
        'schema_version': 1,
        'phase': 'inputs_recorded',
        'repository': os.environ['GITHUB_REPOSITORY'],
        'source_commit': commit,
        'ref': os.environ['GITHUB_REF'],
        'run_id': os.environ['GITHUB_RUN_ID'],
        'run_attempt': os.environ['GITHUB_RUN_ATTEMPT'],
        'run_url': 'https://github.com/' + os.environ['GITHUB_REPOSITORY'] + '/actions/runs/' + os.environ['GITHUB_RUN_ID'],
        'target': {k: os.environ[k] for k in ('MACOS_VERSION', 'KERNEL_CONFIG', 'MACHINE_CONFIG')},
        'dxb_commit': dxb_commit,
        'staged_build_script': digest(dxb / 'build.sh'),
        'source_inputs': {p.relative_to(ROOT).as_posix(): digest(p) for p in inputs},
        'toolchain': {
            'os': command('sw_vers'),
            'architecture': command('uname', '-m'),
            'xcode': command('xcodebuild', '-version'),
            'sdk_version': command('xcrun', '--sdk', 'macosx', '--show-sdk-version'),
            'sdk_build': command('xcrun', '--sdk', 'macosx', '--show-sdk-build-version'),
            'compiler': command('xcrun', 'clang', '--version'),
        },
        'ath10k_target': 'arm64-apple-macos15.2',
        'ath10k_object': digest(ROOT / 'xnu-deps/build/ath10k/out/ath10k.o'),
        'kernel_build_outcome': None,
        'device_tested': False,
    }
    save(record)


def finish(outcome):
    record = json.loads(RECORD.read_text(encoding='utf-8'))
    record['kernel_build_outcome'] = outcome
    record['generated_gpu_sources'] = {
        name: digest(ROOT / 'dxb/xnu' / name)
        for name in GPU_SOURCES if (ROOT / 'dxb/xnu' / name).is_file()
    }
    objects = {}
    object_root = ROOT / 'dxb/build/xnu.obj'
    for stem in ('SweetAdreno', 'SweetFramebuffer', 'sweet_a630'):
        for suffix in ('.o', '.cpo'):
            for path in object_root.rglob(stem + suffix):
                objects[path.relative_to(ROOT).as_posix()] = digest(path)
    record['gpu_objects'] = objects
    if outcome == 'success':
        expected = 'kernel.' + record['target']['KERNEL_CONFIG'].lower() + '.' + record['target']['MACHINE_CONFIG'].lower()
        kernel = ROOT / 'out' / expected
        if not kernel.is_file() or not kernel.stat().st_size:
            raise RuntimeError('Successful kernel step has no nonempty kernel')
        if set(record['generated_gpu_sources']) != set(GPU_SOURCES):
            raise RuntimeError('Successful kernel build is missing patched GPU sources')
        record['kernel'] = {'name': expected, **digest(kernel),
                            'uuid_observation': command('xcrun', 'dwarfdump', '--uuid', str(kernel))}
        # UUID is diagnostic metadata, never a replacement for the file digest.
        record['phase'] = 'kernel_built'
    else:
        record['phase'] = 'kernel_build_incomplete'
    save(record)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('action', choices=('capture', 'finish'))
    parser.add_argument('--outcome', choices=('success', 'failure', 'cancelled', 'skipped'))
    args = parser.parse_args()
    if args.action == 'capture':
        capture()
    else:
        if args.outcome is None:
            parser.error('finish requires --outcome')
        finish(args.outcome)
    print(RECORD.relative_to(ROOT))


if __name__ == '__main__':
    main()
