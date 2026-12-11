#!/usr/bin/env python3
"""Host-only regression suite for LOC protocol, wrapper, snapshot and local CLI."""
import importlib.util
import os
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile
import unittest

HERE = Path(__file__).resolve().parent
PATCHES = HERE.parent.parent / 'xnu/patches-11215'
spec = importlib.util.spec_from_file_location('loc_bridge', HERE / 'loc-bridge.py')
bridge = importlib.util.module_from_spec(spec)
spec.loader.exec_module(bridge)

STUB = r'''
#ifndef LOC_HOST_STUB
#define LOC_HOST_STUB
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <stdio.h>
#include <errno.h>
#ifndef __unused
#define __unused __attribute__((unused))
#endif
#ifdef USER_ADDR_NULL
#undef USER_ADDR_NULL
#endif
#define USER_ADDR_NULL NULL
#define Z_WAITOK 1
#define Z_ZERO 2
#define OID_AUTO 0
#define CTLTYPE_INT 1
#define CTLTYPE_STRING 2
#define CTLTYPE_OPAQUE 3
#define CTLFLAG_RD 4
#define CTLFLAG_RW 8
#define CTLFLAG_LOCKED 16
struct sysctl_oid { int unused; };
struct sysctl_req { void *oldptr; size_t oldlen, oldidx; const void *newptr; size_t newlen, newidx; };
typedef int (*mock_handler_t)(struct sysctl_oid *, void *, int, struct sysctl_req *);
#define SYSCTL_PROC(parent, oid, name, flags, a, b, handler, fmt, desc) \
    static mock_handler_t __attribute__((unused)) mock_handler_##name = handler
static bool mock_root = true;
static uint64_t mock_now;
static inline uint64_t mach_absolute_time(void) { return mock_now * 1000000; }
static inline void absolutetime_to_nanoseconds(uint64_t t, uint64_t *ns) { *ns = t; }
static inline void *kauth_cred_get(void) { return NULL; }
static inline bool kauth_cred_issuser(void *cred) { (void)cred; return mock_root; }
struct mock_mutex { int *group; bool locked; };
#define LCK_GRP_DECLARE(name, label) int name
#define LCK_MTX_DECLARE(name, grp) struct mock_mutex name = { .group = grp }
static inline void lck_mtx_lock(struct mock_mutex *m) { assert(!m->locked); m->locked = true; }
static inline void lck_mtx_unlock(struct mock_mutex *m) { assert(m->locked); m->locked = false; }
static inline void *kalloc_data(size_t size, int flags) { (void)flags; return calloc(1, size); }
static inline void kfree_data(void *ptr, size_t size) { (void)size; free(ptr); }
static inline int mock_out(struct sysctl_req *r, const void *p, size_t n) {
    if (r->oldptr) {
        if (n > r->oldlen - r->oldidx) return ENOMEM;
        memcpy((uint8_t *)r->oldptr + r->oldidx, p, n);
    }
    r->oldidx += n; return 0;
}
static inline int mock_in(struct sysctl_req *r, void *p, size_t n) {
    if (!r->newptr || n > r->newlen - r->newidx) return EINVAL;
    memcpy(p, (const uint8_t *)r->newptr + r->newidx, n); r->newidx += n; return 0;
}
#define SYSCTL_OUT(r, p, n) mock_out(r, p, n)
#define SYSCTL_IN(r, p, n) mock_in(r, p, n)
#endif
'''


def packet(session=1, status=0, satellite=1):
    def tlv(tag, data):
        return struct.pack('<BH', tag, len(data)) + data
    data = (tlv(1, struct.pack('<I', status)) + tlv(2, bytes([session])) +
            tlv(0x10, struct.pack('<d', 0)) + tlv(0x11, struct.pack('<d', 0)) +
            tlv(0x12, struct.pack('<f', 8)) + tlv(0x23, struct.pack('<I', satellite)))
    return struct.pack('<BHHH', 4, 0, 0x24, len(data)) + data


def snapshot(generation=1, sequence=1, raw=None, with_acks=False):
    raw = packet() if raw is None else raw
    packets = [raw]
    if with_acks:
        def ack(message, transaction):
            return struct.pack('<BHHH', 2, transaction, message, 7) + bytes.fromhex('02040000000000')
        packets = [ack(0x22, 1), raw, ack(0x23, 2)]
    records = b''.join(bridge.RECORD.pack(sequence + i, generation, 0, 75, 1, len(value), 123 + i) + value
                       for i, value in enumerate(packets))
    return bridge.HEADER.pack(bridge.MAGIC, 1, generation, len(packets), 0, 24 + len(records)) + records


def status(**values):
    result = dict.fromkeys(bridge.STATUS_FIELDS, 0)
    result.update(format=2, configured=1, ready=1, generation=1, session=1, node=0, port=75)
    result.update(values)
    return result


class ProtocolTests(unittest.TestCase):
    def test_compiled_production_protocol_and_wrapper(self):
        compiler = shutil.which('clang') or shutil.which('cc')
        if compiler is None:
            self.fail('a host C compiler is required for the LOC production wrapper test')
        with tempfile.TemporaryDirectory(prefix='loc-host-') as folder:
            root = Path(folder)
            (root / 'stub.h').write_text(STUB)
            for header in ('kern/clock.h', 'kern/kalloc.h', 'kern/locks.h', 'libkern/libkern.h',
                           'sys/kauth.h', 'sys/sysctl.h', 'sys/systm.h'):
                path = root / header
                path.parent.mkdir(exist_ok=True)
                path.write_text('#include "stub.h"\n')
            for header in ('hakios.loc.h', 'hakios.qrtr.h', 'sweet_loc_protocol.h'):
                shutil.copyfile(PATCHES / header, root / 'sys' / header)
            executable = root / 'test-loc'
            subprocess.run([compiler, '-std=c11', '-Wall', '-Wextra', '-Werror', '-DKERNEL',
                            '-fsanitize=address,undefined', '-fno-omit-frame-pointer',
                            '-I', str(root), '-I', str(PATCHES), str(HERE / 'test-loc-bridge.c'),
                            str(HERE / 'loc-native/loc_native.c'),
                            '-o', str(executable)], check=True)
            subprocess.run([str(executable)], check=True)

    def test_registration_patch_and_stage(self):
        with tempfile.TemporaryDirectory(prefix='loc-stage-') as folder:
            root = Path(folder)
            for directory in ('bsd/conf', 'bsd/dev', 'bsd/sys'):
                (root / directory).mkdir(parents=True, exist_ok=True)
            baseline = ('\n' * 123 + 'bsd/dev/hakios.qmi.c\t\tstandard\n'
                        'bsd/dev/hakios.lx.c\t\tstandard\n')
            (root / 'bsd/conf/files').write_text(baseline)
            subprocess.run(['git', 'apply', '--check', str(PATCHES / '0302-sweet-loc.patch')], cwd=root, check=True)
            subprocess.run(['git', 'apply', str(PATCHES / '0302-sweet-loc.patch')], cwd=root, check=True)
            for stage in ('0290-stage-hakios-wifi.sh', '0302-stage-sweet-loc.sh'):
                subprocess.run(['bash', str(PATCHES / stage)], cwd=root, check=True, timeout=10)
            for target, source in (('bsd/dev/hakios.wifi.c', 'hakios.wifi.c'),
                                   ('bsd/sys/hakios.qrtr.h', 'hakios.qrtr.h'),
                                   ('bsd/dev/hakios.loc.c', 'hakios.loc.c'),
                                   ('bsd/sys/hakios.loc.h', 'hakios.loc.h'),
                                   ('bsd/sys/sweet_loc_protocol.h', 'sweet_loc_protocol.h')):
                self.assertEqual((root / target).read_bytes(), (PATCHES / source).read_bytes())
            self.assertEqual((root / 'bsd/conf/files').read_text().count('bsd/dev/hakios.loc.c'), 1)


class SnapshotTests(unittest.TestCase):
    def test_offline_is_not_hardware_confirmation(self):
        parsed = bridge.parse_snapshot(snapshot())
        self.assertEqual(parsed['records'][0]['node'], 0)
        result = bridge.report_summary(parsed)
        self.assertTrue(result['satellite_used_in_packets'])
        self.assertFalse(result['gnss_fix_verified'])
        self.assertFalse(result['ios_provider_installed'])

    def test_strict_snapshot_boundaries(self):
        valid = snapshot()
        invalid = [valid[:23], valid + b'\0', valid[:-1], valid[:4] + struct.pack('<I', 2) + valid[8:]]
        for offset, number in ((12, 9), (20, 12), (28, 2), (24, 0), (36, 0), (40, 256), (44, 4097)):
            malformed = bytearray(valid)
            struct.pack_into('<I', malformed, offset, number)
            invalid.append(malformed)
        for raw in invalid:
            with self.subTest(raw=raw[:24]), self.assertRaises(ValueError):
                bridge.parse_snapshot(raw)

    def test_success_requires_current_acks_and_done(self):
        parsed = bridge.parse_snapshot(snapshot(with_acks=True))
        final = status(state=9, outcome=1, start_accepted=1, stop_acked=1, gnss_fix=1)
        self.assertTrue(bridge.report_summary(parsed, final, True)['gnss_fix_verified'])
        for field, value in (('generation', 2), ('state', 10), ('outcome', 2), ('pending', 1),
                             ('start_accepted', 0), ('stop_acked', 0), ('gnss_fix', 0)):
            with self.subTest(field=field):
                self.assertFalse(bridge.report_summary(parsed, final | {field: value}, True)['gnss_fix_verified'])

    def test_status_strictness(self):
        valid = ' '.join(f'{k}={v}' for k, v in status().items())
        self.assertEqual(bridge.parse_status(valid.encode() + b'\0')['format'], 2)
        for bad in (valid + ' state=1', valid.replace('format=2', 'format=1'),
                    valid.replace('ready=1', 'ready=2'), valid.replace('generation=1', 'generation=4294967296')):
            with self.assertRaises(ValueError):
                bridge.parse_status(bad)

    def test_private_raw_permissions(self):
        with tempfile.TemporaryDirectory() as folder:
            root = bridge.private_directory(Path(folder) / 'session')
            path = root / 'packet.qmi'
            bridge.private_write(path, packet())
            self.assertEqual(root.stat().st_mode & 0o777, 0o700)
            self.assertEqual(path.stat().st_mode & 0o777, 0o600)
            with self.assertRaises(FileExistsError):
                bridge.private_write(path, packet())

    def test_live_waits_for_new_generation_and_stops(self):
        class API:
            def __init__(self):
                self.controls, self.reads, self.poll = [], 0, 0
            def control(self, seconds):
                self.controls.append(seconds)
            def status(self):
                self.poll += 1
                if self.poll <= 2:
                    return status(state=9, outcome=1, start_accepted=1, stop_acked=1, gnss_fix=1)
                return status(generation=2, state=9, outcome=1, start_accepted=1, stop_acked=1, gnss_fix=1)
            def read(self, name):
                self.reads += 1
                return snapshot(generation=2, with_acks=True)
        api = API()
        with tempfile.TemporaryDirectory() as folder:
            result = bridge.run_session(api, 1, Path(folder), pause=lambda _: None)
        self.assertEqual(api.controls, [1, 0])
        self.assertEqual(api.reads, 1)
        self.assertEqual(result['generation'], 2)
        self.assertTrue(result['gnss_fix_verified'])

    def test_live_stops_on_snapshot_failure(self):
        class API:
            def __init__(self):
                self.controls = []
            def control(self, seconds):
                self.controls.append(seconds)
            def status(self):
                return status(generation=2 if self.controls else 1, state=9)
            def read(self, name):
                return b'broken'
        api = API()
        with tempfile.TemporaryDirectory() as folder, self.assertRaises(ValueError):
            bridge.run_session(api, 1, Path(folder), pause=lambda _: None)
        self.assertEqual(api.controls, [1, 0])


    def test_mixed_sources_and_status_mismatch_rejected(self):
        valid = snapshot(with_acks=True)
        second = 24 + bridge.RECORD.size + 14
        for offset, number in ((second + 8, 1), (second + 12, 76), (second + 16, 2)):
            raw = bytearray(valid)
            struct.pack_into('<I', raw, offset, number)
            with self.assertRaises(ValueError):
                bridge.parse_snapshot(raw)
        parsed = bridge.parse_snapshot(valid)
        final = status(state=9, outcome=1, start_accepted=1, stop_acked=1, gnss_fix=1)
        for field, value in (('node', 1), ('port', 76), ('session', 2)):
            self.assertFalse(bridge.report_summary(parsed, final | {field: value}, True)['gnss_fix_verified'])
        self.assertFalse(bridge.report_summary(bridge.parse_snapshot(snapshot()), final, True)['gnss_fix_verified'])

    def test_exclusive_local_control_lock(self):
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / 'lock'
            with bridge.exclusive_session(path):
                with self.assertRaises(BlockingIOError):
                    with bridge.exclusive_session(path):
                        self.fail('a second controller acquired the lock')
            with bridge.exclusive_session(path):
                self.assertEqual(path.stat().st_mode & 0o777, 0o600)

    def test_changed_generation_does_not_stop_other_session(self):
        class API:
            def __init__(self):
                self.controls = []
            def control(self, seconds):
                self.controls.append(seconds)
            def status(self):
                return status(generation=3 if self.controls else 1, state=9)
        api = API()
        with tempfile.TemporaryDirectory() as folder, self.assertRaises(RuntimeError):
            bridge.run_session(api, 1, Path(folder), pause=lambda _: None)
        self.assertEqual(api.controls, [1])


if __name__ == '__main__':
    unittest.main(verbosity=2)
