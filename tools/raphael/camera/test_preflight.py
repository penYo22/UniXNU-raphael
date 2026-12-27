"""Apply the actual camera patch, compile for arm64 and run against mock MMIO."""
from contextlib import redirect_stdout
import io
import os
from pathlib import Path
import runpy
import subprocess
import tempfile
from types import SimpleNamespace
import unittest

ROOT = Path(__file__).resolve().parents[3]
STUBS = r'''
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#define ARM64_BOARD_CONFIG_SWEET 1
#define EPERM 1
#define EIO 5
#define ENXIO 6
#define EBUSY 16
#define ENODEV 19
#define ETIMEDOUT 60
#define ENOTSUP 45
#define EOVERFLOW 84
#define USER_ADDR_NULL 0
typedef uintptr_t vm_offset_t;
typedef size_t vm_size_t;
struct request { uintptr_t oldptr, newptr; };
#define SYSCTL_HANDLER_ARGS (int oidp, int arg1, int arg2, struct request *req)
#define SYSCTL_PROC(parent, id, name, flags, a, b, handler, c, d) \
    int invoke(struct request *req) { return handler(0, 0, 0, req); }
#define SYSCTL_OUT(req, buf, size) ((int)(size))
extern bool sweet_board_raphael(void), PE_parse_boot_argn(const char *, int *, int);
extern bool kauth_cred_issuser(int);
extern int kauth_cred_get(void), sysctl_handle_string(int, char *, size_t, struct request *);
extern int snprintf(char *, size_t, const char *, ...);
static const int gpu_board_a640 = 1;
static const int *gb;
static vm_offset_t cmddb;
extern int cmddb_lookup(const char *, uint32_t *, uint16_t *, unsigned, unsigned *);
'''

TEST = r'''
#include <assert.h>
#include <string.h>
static const uint32_t pages[] = {0x108000,0x390c000,0x3910000,0x351c000,0x3958000,0x3960000};
static uint32_t mem[6][4096], original[6][4096];
static int root, board, arg, maps, fail, out;
static unsigned lookups, fault;
int cmddb_lookup(const char *key, uint32_t *address, uint16_t *vals, unsigned max, unsigned *num) {
    static const char *const expected[] = {"ldoa17", "bobc1", "smpa5", "smpc8"};
    unsigned i = lookups++ % 4;
    assert(!strcmp(key, expected[i]) && !vals && !max && !num && cmddb);
    *address = 0x40000 + 16*i;
    if (i == 3 && fault == 1) return -1;
    if (i == 3 && fault == 2) return 3;
    if (i == 3 && fault == 3) *address = 0x30000;
    if (i == 3 && fault == 4) *address = 0x40000;
    return 4;
}
bool sweet_board_raphael(void) { return board; }
bool PE_parse_boot_argn(const char *name, int *mode, int size) {
    assert(!strcmp(name,"raphael_cam") && size == sizeof(*mode));
    *mode = arg;
    return arg != -1;
}
int kauth_cred_get(void) { return root; }
bool kauth_cred_issuser(int cred) { return cred; }
vm_offset_t ml_io_map(vm_offset_t address, vm_size_t size) {
    assert(maps < 6 && pages[maps] == address && size == sizeof(mem[0]));
    if (fail == maps) return 0;
    return (vm_offset_t)mem[maps++];
}
int sysctl_handle_string(int oid, char *text, size_t cap, struct request *req) {
    assert(!oid && cap == 256 && req->oldptr && !req->newptr);
    assert(!strcmp(text,"raphael_camera v1 port=0 id_read=0 expected=0586 addr=1a reg=0016 "
        "vrm_mask=f gcc_ahb=80000002 gcc_xo=00000001"
        " mclk=004:0 sda=007:1 scl=007:0 reset=200:2 vdig=000:3 vio=001:1"));
    ++out;
    return 0;
}
int main(void) {
    assert(!raphael_camera_vrm_mask() && !lookups);
    gb = &gpu_board_a640;
    assert(!raphael_camera_vrm_mask() && !lookups);
    cmddb = 1;
    for (fault = 1; fault <= 3; ++fault) assert(raphael_camera_vrm_mask() == 7);
    assert(!raphael_camera_vrm_mask());
    fault = lookups = 0;
    struct request req = {1,0};
    assert(invoke(&req) == EPERM);
    root = 1; arg = 1;
    assert(invoke(&req) == ENOTSUP);
    board = 1;
    for (arg=-1; arg<=2; ++arg) if (arg != 1) assert(invoke(&req) == ENOTSUP);
    arg = 1; req.newptr = 1;
    assert(invoke(&req) == EPERM);
    req.newptr = req.oldptr = 0;
    assert(invoke(&req) == 256);
    req.oldptr = 1; rc_busy = 1;
    assert(invoke(&req) == EBUSY && !maps && !out && !lookups);
    rc_busy = 0; fail = 2;
    assert(invoke(&req) == ENXIO && maps == 2 && !rc_busy && !out);
    fail = -1;
    mem[0][0x3008/4] = 0x80000002; mem[0][0x3044/4] = 1;
    mem[1][1024] = 4; mem[2][1024] = 7; mem[2][1025] = 1; mem[2][2048] = 7;
    mem[3][0] = 0x200; mem[3][1] = 2; mem[4][2049] = 3;
    mem[5][1024] = 0x401; mem[5][1025] = 5;
    memcpy(original, mem, sizeof(mem));
    assert(!invoke(&req) && !invoke(&req) && maps == 6 && out == 2);
    char small[10];
    assert(rc_snapshot(small, sizeof(small)) == EOVERFLOW);
    assert(!memcmp(original, mem, sizeof(mem)));
    mem[2][1024] = UINT32_MAX;
    assert(invoke(&req) == EIO && !rc_busy && out == 2);
    return 0;
}
'''


class Preflight(unittest.TestCase):
    def test_imx586_bus(self):
        clang = [os.environ.get('CLANG', 'clang'), '-std=c11', '-Wall', '-Wextra', '-Werror', '-O2',
                 '-I', str(ROOT/'xnu/patches-11215')]
        code = '''#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#define ENXIO 6
#define EBUSY 16
#define ENODEV 19
#define ETIMEDOUT 60
#include "raphael_imx586.h"
int probe(const struct rc_sensor_ops *ops, struct rc_probe_result *result) {
    return rc_identify_main(ops, result);
}
'''
        with tempfile.TemporaryDirectory(prefix='raphael-imx586-') as tmp:
            subprocess.run(clang + ['-target', 'arm64-apple-darwin', '-ffreestanding', '-x', 'c', '-c', '-',
                                    '-o', 'sensor.o'], input=code, text=True, cwd=tmp, check=True)
            subprocess.run(clang + [str(Path(__file__).resolve().with_name('test_imx586.c')), '-o', 'sensor'],
                           cwd=tmp, check=True)
            subprocess.run(['./sensor'], cwd=tmp, timeout=5, check=True)

    def test_camera_sysctl(self):
        checker = runpy.run_path(str(ROOT/'tools/raphael/check-patch-series.py'))
        method = runpy.run_path(str(ROOT/'tools/raphael/test-official-gpu.py'))['method']
        patches = ROOT/'xnu/patches-11215'
        with tempfile.TemporaryDirectory(prefix='raphael-camera-') as tmp:
            repo = Path(tmp)
            subprocess.run(['git', 'init', '-q', tmp], check=True)
            args = SimpleNamespace(patch_dir=patches, through=None, check_hunks_only=False)
            with redirect_stdout(io.StringIO()):
                self.assertEqual(checker['replay'](args, {'bsd/dev/raphael_camera.c', 'bsd/dev/sweet_a630.c'}, repo), 0)
            (repo/'bsd/conf').mkdir()
            (repo/'bsd/conf/files').touch()
            subprocess.run(['bash', str(patches/'0314-stage-raphael-camera.sh')], cwd=tmp, check=True)
            source = (repo/'bsd/dev/raphael_camera.c').read_text()
            gpu = (repo/'bsd/dev/sweet_a630.c').read_text()
            vrm = method(gpu, 'unsigned\nraphael_camera_vrm_mask(void)')
            code = STUBS + vrm + '\n' + '\n'.join(line for line in source.splitlines()
                if not line.startswith('#include') or 'raphael_imx586.h' in line) + '\n'
            clang = [os.environ.get('CLANG', 'clang'), '-std=c11', '-Wall', '-Wextra', '-Werror', '-O2', '-Ibsd/dev']
            subprocess.run(clang + ['-target', 'arm64-apple-darwin', '-ffreestanding', '-x', 'c', '-c', '-',
                                    '-o', 'camera.o'], input=code, text=True, cwd=tmp, check=True)
            subprocess.run(clang + ['-x', 'c', '-', '-o', 'check'], input=code + TEST, text=True, cwd=tmp, check=True)
            subprocess.run(['./check'], cwd=tmp, timeout=5, check=True)


if __name__ == '__main__':
    unittest.main()
