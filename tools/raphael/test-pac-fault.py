#!/usr/bin/env python3
"""Exercise production PAC wrappers with host API stubs, not an XNU build."""
from pathlib import Path
import os
import re
import shutil
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]
PATCH = ROOT / 'xnu/patches-11215/0300-sweet-pac-emulation.patch'


def wrapper_source():
    added = '\n'.join(line[1:] for line in PATCH.read_text().splitlines()
                      if line.startswith('+') and not line.startswith('+++'))
    functions = []
    for name in ('sweet_pac_copyin64', 'sweet_pac_fault', 'sweet_emulate_pac'):
        match = re.search(r'^static (?:int|bool|void __dead2)\n' + name +
                          r'\([^\n]+\)\n\{', added, re.M)
        if match is None:
            raise RuntimeError('production ' + name + ' definition not found')
        start = match.start()
        pos = added.index('{', start)
        depth = 1
        end = pos + 1
        while depth and end < len(added):
            depth += (added[end] == '{') - (added[end] == '}')
            end += 1
        if depth:
            raise RuntimeError('unterminated production ' + name)
        functions.append(added[start:end])
    return '\n\n'.join(functions)


PRELUDE = r'''
#include <assert.h>
#include <setjmp.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include "sweet_pacemu.h"
#ifndef __dead2
#define __dead2 __attribute__((noreturn))
#endif
#ifndef __unused
#define __unused __attribute__((unused))
#endif
#define KERN_INVALID_ADDRESS 1
#define KERN_PROTECTION_FAILURE 2
#define EXC_BAD_ACCESS 1
#define ESR_EC_SHIFT 26
#define ESR_EC_MASK (UINT64_C(0x3f) << ESR_EC_SHIFT)
#define VM_USER_STRIP_TBI(addr) ((addr) & UINT64_C(0x00ffffffffffffff))
#define os_atomic_inc_orig(address, order) ((*(address))++)
enum { ESR_EC_DABORT_EL0 = 0x24,
       FSC_PERMISSION_FAULT_L1 = 0x0d,
       FSC_PERMISSION_FAULT_L2 = 0x0e,
       FSC_PERMISSION_FAULT_L3 = 0x0f };
#define ISS_DA_FSC(esr) ((esr) & UINT64_C(0x3f))
typedef uint64_t user_addr_t;
typedef int64_t mach_exception_data_type_t;
/* FP, LR and SP are deliberately separate from the x0..x28 array. These
 * stubs enforce the wrapper's choice of saved-state accessors; they do not
 * claim to reproduce the binary layout or all XNU accessor semantics. */
typedef struct {
    uint64_t x[29], fp, lr, sp, pc, esr, far, untouched;
} arm_saved_state_t;
struct host_thread { struct { uint64_t recover_esr, recover_far; } machine; };
typedef struct host_thread *thread_t;
static struct host_thread host_thread;
static arm_saved_state_t saved;
static jmp_buf exception_return;
static mach_exception_data_type_t observed[2];
static unsigned cases, load_calls;
static uint64_t expected_load_addr, load_value, load_esr, load_far;
static int load_error, partial_load;
static thread_t current_thread(void) { return &host_thread; }
static uint64_t get_saved_state_reg(arm_saved_state_t *s, unsigned r) { assert(r < 29); return s->x[r]; }
static uint64_t get_saved_state_fp(arm_saved_state_t *s) { return s->fp; }
static uint64_t get_saved_state_lr(arm_saved_state_t *s) { return s->lr; }
static uint64_t get_saved_state_sp(arm_saved_state_t *s) { return s->sp; }
static uint64_t get_saved_state_pc(arm_saved_state_t *s) { return s->pc; }
static void set_user_saved_state_reg(arm_saved_state_t *s, unsigned r, register_t v) { assert(r < 29); s->x[r] = v; }
static void set_saved_state_fp(arm_saved_state_t *s, register_t v) { s->fp = v; }
static void set_user_saved_state_lr(arm_saved_state_t *s, register_t v) { s->lr = v; }
static void set_saved_state_sp(arm_saved_state_t *s, register_t v) { s->sp = v; }
static void set_user_saved_state_pc(arm_saved_state_t *s, register_t v) { s->pc = v; }
static void set_saved_state_esr(arm_saved_state_t *s, uint64_t v) { s->esr = v; }
static void set_saved_state_far(arm_saved_state_t *s, uint64_t v) { s->far = v; }
static int copyin(user_addr_t address, char *value, size_t size) {
    assert(size == sizeof(load_value));
    assert(address == expected_load_addr);
    /* A new emulation must not consume recovery data from an earlier fault. */
    assert(host_thread.machine.recover_esr == 0);
    assert(host_thread.machine.recover_far == 0);
    load_calls++;
    if (partial_load) memcpy(value, &load_value, size / 2);
    if (load_error) {
        host_thread.machine.recover_esr = load_esr;
        host_thread.machine.recover_far = load_far;
        return load_error;
    }
    memcpy(value, &load_value, size);
    return 0;
}
static void __dead2 exception_triage(int type, const mach_exception_data_type_t *codes, int count) {
    assert(type == EXC_BAD_ACCESS && count == 2);
    observed[0] = codes[0]; observed[1] = codes[1];
    longjmp(exception_return, 1);
}
'''
HARNESS = r'''
static void reset(void) {
    memset(&saved, 0, sizeof(saved));
    for (unsigned r = 0; r < 29; r++) saved.x[r] = UINT64_C(0x110000) + r * 256;
    saved.fp = UINT64_C(0x29f000); saved.lr = UINT64_C(0x30a000);
    saved.sp = UINT64_C(0x31b000); saved.pc = UINT64_C(0x12345000);
    saved.esr = UINT64_C(0x2000000); saved.far = UINT64_C(0x77770000);
    saved.untouched = UINT64_C(0xfeedc0de);
    host_thread.machine.recover_esr = UINT64_C(0xdead);
    host_thread.machine.recover_far = UINT64_C(0xbad0);
    observed[0] = observed[1] = -1;
    load_calls = 0; load_error = partial_load = 0;
    load_esr = load_far = expected_load_addr = 0;
    load_value = UINT64_C(0xaabbccddeeff0011);
}
static void same_state(const arm_saved_state_t *expected) {
    assert(memcmp(&saved, expected, sizeof(saved)) == 0);
    cases++;
}
static void invoke_fault(uint64_t requested) {
    if (setjmp(exception_return) == 0) {
        sweet_pac_fault(&saved, requested);
        abort();
    }
}
/* 0: unhandled, 1: handled, 2: EXC_BAD_ACCESS. */
static int invoke(uint32_t instruction) {
    if (setjmp(exception_return) == 0) return sweet_emulate_pac(&saved, instruction) ? 1 : 0;
    return 2;
}
static uint32_t ldraa(unsigned rd, unsigned rn, int writeback) {
    /* LDRAA Xt, [Xn|SP, #8]{!}, based on the existing decoded opcode. */
    return UINT32_C(0xf8201400) | (writeback ? UINT32_C(0x800) : 0) | (rn << 5) | rd;
}
int main(void) {
    arm_saved_state_t expected;
    /* Direct fault wrapper: an unaligned copy can fault on the next page. */
    reset(); expected = saved;
    host_thread.machine.recover_esr = (UINT64_C(0x25) << ESR_EC_SHIFT) | UINT64_C(0x47);
    host_thread.machine.recover_far = UINT64_C(0x12345000);
    invoke_fault(UINT64_C(0x12344ffc));
    assert(observed[0] == KERN_INVALID_ADDRESS && observed[1] == 0x12345000);
    expected.esr = (UINT64_C(0x24) << ESR_EC_SHIFT) | UINT64_C(0x47);
    expected.far = UINT64_C(0x12345000); same_state(&expected);

    /* No hardware abort: do not publish stale recovery ESR/FAR. */
    reset(); expected = saved; host_thread.machine.recover_esr = 0;
    invoke_fault(UINT64_MAX);
    assert(observed[0] == KERN_INVALID_ADDRESS && (uint64_t)observed[1] == UINT64_MAX);
    same_state(&expected);

    /* Replay the observed WebContent RETAB through the actual state wrapper. */
    reset(); saved.pc = UINT64_C(0x157e078040c4); saved.lr = UINT64_C(0x19cb07390);
    expected = saved; expected.pc = saved.lr;
    assert(invoke(UINT32_C(0xd65f0fff)) == 1);
    assert(load_calls == 0); same_state(&expected);

    /* BLRAA X30, X1 must branch to the old LR before replacing it. */
    reset(); expected = saved; expected.pc = saved.lr; expected.lr = saved.pc + 4;
    assert(invoke(UINT32_C(0xd73f0801) | (30u << 5)) == 1);
    same_state(&expected);

    /* BRAA X29, X1 must read FP, not run past x0..x28. */
    reset(); expected = saved; expected.pc = saved.fp;
    assert(invoke(UINT32_C(0xd71f0801) | (29u << 5)) == 1);
    same_state(&expected);

    /* Each destination path has distinct state and checks untouched fields. */
    for (unsigned rd = 28; rd <= 30; rd++) {
        reset(); saved.x[1] = UINT64_C(0x8000); expected = saved;
        expected_load_addr = UINT64_C(0x8008); expected.x[1] += 8; expected.pc += 4;
        if (rd < 29) expected.x[rd] = load_value;
        else if (rd == 29) expected.fp = load_value;
        else expected.lr = load_value;
        assert(invoke(ldraa(rd, 1, 1)) == 1);
        assert(load_calls == 1); same_state(&expected);
    }

    /* SP writeback and XZR destination: write SP, discard the loaded value. */
    reset(); expected = saved; expected_load_addr = saved.sp + 8;
    expected.sp += 8; expected.pc += 4;
    assert(invoke(ldraa(31, 31, 1)) == 1);
    assert(load_calls == 1); same_state(&expected);

    /* TBI stripping affects copyin only; base writeback keeps the original tag. */
    reset(); saved.x[1] = UINT64_C(0xab00000000123000); expected = saved;
    expected_load_addr = UINT64_C(0x123008);
    expected.x[0] = load_value; expected.x[1] += 8; expected.pc += 4;
    assert(invoke(ldraa(0, 1, 1)) == 1);
    assert(load_calls == 1); same_state(&expected);

    /* A partial copy followed by EFAULT cannot commit a destination, base or PC. */
    reset(); saved.x[1] = UINT64_C(0x12344ff4); expected = saved;
    expected_load_addr = UINT64_C(0x12344ffc); partial_load = load_error = 1;
    load_esr = (UINT64_C(0x25) << ESR_EC_SHIFT) | UINT64_C(0x47);
    load_far = UINT64_C(0x12345000);
    expected.esr = (UINT64_C(0x24) << ESR_EC_SHIFT) | UINT64_C(0x47);
    expected.far = load_far;
    assert(invoke(ldraa(30, 1, 1)) == 2);
    assert(load_calls == 1 && observed[0] == KERN_INVALID_ADDRESS && observed[1] == (int64_t)load_far);
    same_state(&expected);

    /* Failed pre-index loads from Xn, FP, LR and SP never commit base/destination/PC. */
    for (unsigned rn = 1; rn <= 3; rn++) {
        unsigned base_reg = rn == 1 ? 2 : rn == 2 ? 29 : 30;
        reset(); expected = saved; load_error = 1;
        uint64_t base = base_reg == 29 ? saved.fp : base_reg == 30 ? saved.lr : saved.x[base_reg];
        expected_load_addr = base + 8;
        load_far = expected_load_addr + 0x1000;
        load_esr = (UINT64_C(0x25) << ESR_EC_SHIFT) | (rn == 2 ? FSC_PERMISSION_FAULT_L2 : 0x07);
        expected.esr = (UINT64_C(0x24) << ESR_EC_SHIFT) | (load_esr & UINT64_C(0x01ffffff));
        expected.far = load_far;
        assert(invoke(ldraa(0, base_reg, 1)) == 2);
        assert(load_calls == 1 && observed[0] == (rn == 2 ? KERN_PROTECTION_FAILURE : KERN_INVALID_ADDRESS));
        assert(observed[1] == (int64_t)load_far); same_state(&expected);
    }
    reset(); saved.sp = UINT64_C(0x123000); expected = saved; load_error = 1;
    expected_load_addr = saved.sp + 8;
    load_far = expected_load_addr + 0x1000;
    load_esr = (UINT64_C(0x25) << ESR_EC_SHIFT) | 0x07;
    expected.esr = (UINT64_C(0x24) << ESR_EC_SHIFT) | 0x07; expected.far = load_far;
    assert(invoke(ldraa(29, 31, 1)) == 2);
    assert(load_calls == 1 && observed[0] == KERN_INVALID_ADDRESS && observed[1] == (int64_t)load_far);
    same_state(&expected);

    /* Check every FSC: only explicit permission levels map to protection. */
    for (unsigned fsc = 0; fsc < 64; fsc++) {
        reset(); expected = saved;
        host_thread.machine.recover_esr = (UINT64_C(0x25) << ESR_EC_SHIFT) | fsc;
        host_thread.machine.recover_far = UINT64_C(0x12345000);
        invoke_fault(UINT64_C(0x12344ffc));
        int64_t code = fsc >= FSC_PERMISSION_FAULT_L1 && fsc <= FSC_PERMISSION_FAULT_L3 ? KERN_PROTECTION_FAILURE : KERN_INVALID_ADDRESS;
        assert(observed[0] == code && observed[1] == 0x12345000);
        expected.esr = (UINT64_C(0x24) << ESR_EC_SHIFT) | fsc;
        expected.far = UINT64_C(0x12345000); same_state(&expected);
    }

    /* A rejected range with no recorded abort must not use stale recovery data. */
    reset(); saved.sp = UINT64_C(0x123000); expected = saved;
    expected_load_addr = saved.sp + 8; load_error = 1;
    assert(invoke(ldraa(29, 31, 1)) == 2);
    assert(load_calls == 1 && observed[0] == KERN_INVALID_ADDRESS && observed[1] == (int64_t)expected_load_addr);
    same_state(&expected);

    reset(); expected = saved; expected.pc += 4; /* PACIA X0, X1 */
    assert(invoke(UINT32_C(0xdac10020)) == 1);
    assert(load_calls == 0); same_state(&expected);

    /* The decoder must leave other instructions and recovery data untouched. */
    reset(); expected = saved;
    assert(invoke(UINT32_C(0xd65f03c0)) == 0);
    assert(load_calls == 0 && observed[0] == -1);
    assert(host_thread.machine.recover_esr == UINT64_C(0xdead));
    assert(host_thread.machine.recover_far == UINT64_C(0xbad0));
    same_state(&expected);
    printf("PASS PAC production wrappers: %u saved-state cases (host API stubs, ASan/UBSan; not XNU target compilation)\n", cases);
    return 0;
}
'''


def main():
    requested = os.environ.get('CC')
    compiler = shutil.which(requested) if requested else (shutil.which('clang') or shutil.which('cc'))
    if not compiler:
        raise RuntimeError('host C compiler not found')
    with tempfile.TemporaryDirectory(prefix='pac-fault-host-') as temporary:
        directory = Path(temporary)
        source = directory / 'pac-wrappers.c'
        executable = directory / 'pac-wrappers'
        source.write_text(PRELUDE + '\n' + wrapper_source() + '\n' + HARNESS)
        subprocess.run([compiler, '-std=c11', '-O1', '-g', '-Wall', '-Wextra', '-Werror',
                        '-fno-omit-frame-pointer', '-fsanitize=address,undefined',
                        '-I' + str(ROOT / 'xnu/patches-11215'),
                        str(source), '-o', str(executable)], check=True, timeout=30)
        subprocess.run([str(executable)], check=True, timeout=10)


if __name__ == '__main__':
    main()
