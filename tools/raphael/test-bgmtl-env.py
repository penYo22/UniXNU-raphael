#!/usr/bin/env python3
"""Compile the actual bgmtl-env gate with an in-memory syscall mock."""
from __future__ import annotations
import argparse
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
SOURCE = HERE / 'bgmtl-env' / 'bgmtl_env.c'
HARNESS = HERE / 'test-bgmtl-env.c'
SC6 = re.compile(r'(?ms)^static long\s*\nsc6\(long n, long a, long b, long c, long d, long e, long f\)\s*\n\{.*?^\}')
DECL = 'static long sc6(long n, long a, long b, long c, long d, long e, long f);'
CONSTRUCTOR = '__attribute__((constructor))'

def host_source(source: str) -> str:
    matches = list(SC6.finditer(source))
    if len(matches) != 1 or 'svc #0x80' not in matches[0].group():
        raise ValueError('expected exactly one raw AArch64 sc6 body')
    generated = SC6.sub(DECL, source, count=1)
    if generated.count(CONSTRUCTOR) != 1:
        raise ValueError('expected exactly one constructor attribute')
    generated = generated.replace(CONSTRUCTOR, '', 1)
    if '__asm__' in generated or 'svc #0x80' in generated:
        raise ValueError('unexpected target assembly remains')
    if re.search(r'\b(?:unsigned\s+long|long\s+long|long\s+double)\b', generated):
        raise ValueError('production long type changed; review host LP64 mapping')
    return generated

def compiler_path(requested: str | None) -> str:
    if requested:
        resolved = shutil.which(requested)
        if resolved:
            return resolved
        if Path(requested).is_file():
            return str(Path(requested).resolve())
        raise ValueError(f'compiler executable not found: {requested}')
    for name in ('clang', 'gcc', 'cc', 'cl'):
        resolved = shutil.which(name)
        if resolved:
            return resolved
    raise ValueError('no host C compiler found; set CC or pass --cc /path/to/clang')

def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--cc', default=os.environ.get('CC'))
    parser.add_argument('--source', type=Path, default=SOURCE)
    parser.add_argument('--cflag', action='append', default=[])
    args = parser.parse_args(argv)
    try:
        source_path = args.source.resolve(strict=True)
        generated = host_source(source_path.read_text(encoding='utf-8'))
        if not HARNESS.is_file():
            raise ValueError(f'C harness not found: {HARNESS}')
        compiler = compiler_path(args.cc)
        with tempfile.TemporaryDirectory(prefix='bgmtl-env-test-') as tmp:
            directory = Path(tmp)
            (directory / 'bgmtl_env.host.c').write_text(generated, encoding='utf-8')
            executable = directory / ('bgmtl-env-test.exe' if os.name == 'nt' else 'bgmtl-env-test')
            if Path(compiler).name.lower() in {'cl', 'cl.exe'}:
                command = [compiler, '/nologo', '/std:c11', '/W4', '/WX', f'/I{directory}', *args.cflag, str(HARNESS), f'/Fe:{executable}', f"/Fo:{directory / 'harness.obj'}"]
            else:
                command = [compiler, '-std=c11', '-O1', '-Wall', '-Wextra', '-Werror', '-I', str(directory), *args.cflag, str(HARNESS), '-o', str(executable)]
            print(f'Production source: {source_path}\nCompiler: {compiler}', flush=True)
            subprocess.run(command, cwd=directory, check=True, timeout=60)
            subprocess.run([str(executable)], cwd=directory, check=True, timeout=15)
        return 0
    except (OSError, ValueError, subprocess.CalledProcessError, subprocess.TimeoutExpired) as exc:
        print(f'bgmtl-env regression FAILED: {exc}', file=sys.stderr)
        return 1

if __name__ == '__main__':
    raise SystemExit(main())
