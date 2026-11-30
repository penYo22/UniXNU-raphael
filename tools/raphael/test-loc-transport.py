#!/usr/bin/env python3
"""Compile actual nonblocking GLINK/QRTR send functions with host I/O mocks."""
from __future__ import annotations
import argparse
from pathlib import Path
import re
import shutil
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent
SOURCE = HERE.parents[1] / 'xnu/patches-11215/hakios.wifi.c'
NAMES = ('glink_try_send', 'qrtr_try_out_packet', 'qrtr_try_send', 'qrtr_close_nowait')


def braced(source: str, pattern: str, terminator: str = '') -> str:
    hits = list(re.finditer(pattern, source, re.MULTILINE))
    if len(hits) != 1:
        raise ValueError(f'expected one production definition: {pattern}')
    start = hits[0].start()
    opening = source.index('{', start)
    depth = 1
    end = opening + 1
    while depth and end < len(source):
        depth += (source[end] == '{') - (source[end] == '}')
        end += 1
    if depth:
        raise ValueError('unterminated production definition')
    if terminator:
        suffix = re.match(r'\s*' + re.escape(terminator), source[end:])
        if not suffix:
            raise ValueError(f'missing terminator {terminator}')
        end += suffix.end()
    return source[start:end]


def production(source: str) -> str:
    chunks = []
    for name in ('GLINK_RESERVE', 'GLINK_US', 'HAKIOS_QRTR_MAX', 'QRTR_US', 'QRTR_CONTROL'):
        lines = re.findall(r'^#define\s+' + name + r'\s+[^\n]+', source, re.MULTILINE)
        if len(lines) != 1:
            raise ValueError(f'expected one macro {name}')
        chunks.extend(lines)
    for name in ('glink_message', 'qrtr_header', 'qrtr_control', 'hakios_qrtr_port'):
        chunks.append(braced(source, r'^struct ' + name + r'\s*\{', ';'))
    chunks.append(braced(source, r'^static struct \{\s*\n\s*uint32_t descriptor,', 'glink;'))
    chunks.append('static int glink_lock, qrtr_lock;\nstatic uint32_t qrtr_peer, qrtr_out;\nstatic bool qrtr_peer_known;')
    for name in NAMES:
        chunks.append(braced(source, r'^static (?:int|void)\s*\n' + name + r'\([^;]+?\)\s*\{'))
    return '\n\n'.join(chunks)


PRELUDE = r'''
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#define Z_NOWAIT 1u
#define Z_ZERO 2u
#define GLINK_DATA 9u
#define GLINK_INTENT_REQUEST 7u
#define QRTR_DATA 1u
#define QRTR_DEL_CLIENT 6u
typedef void (*hakios_qrtr_receive_t)(void);
typedef void (*hakios_qrtr_server_t)(void);
static void lck_mtx_lock(int *lock);
static void lck_mtx_unlock(int *lock);
static bool glink_put(const void *, uint32_t, const void *, uint32_t);
static uint64_t now_us(void);
static void *kalloc_data(size_t, unsigned);
static void kfree_data(void *, size_t);
'''

HARNESS = r'''
static const char *case_name;
static unsigned passed, put_calls, allocations, frees, requests;
static bool room, allocation_failure;
static uint64_t clock_us = 1000000;
static unsigned char wire[16384];
static uint32_t wire_length;
static size_t allocation_size;
static void *allocation;
static struct hakios_qrtr_port *closing;
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL [%s] line %d: %s\n", case_name, __LINE__, #x); exit(1); } } while (0)
static void lck_mtx_lock(int *lock) { CHECK(*lock == 0); *lock = 1; }
static void lck_mtx_unlock(int *lock) { CHECK(*lock == 1); *lock = 0; }
static uint64_t now_us(void) { return clock_us; }
static void *kalloc_data(size_t length, unsigned flags) {
    CHECK(flags == (Z_NOWAIT | Z_ZERO));
    CHECK(allocation == NULL);
    CHECK(qrtr_lock == 0 && glink_lock == 0);
    if (closing) CHECK(closing->number == 0);
    allocations++;
    if (allocation_failure) return NULL;
    allocation_size = length;
    allocation = calloc(1, length);
    CHECK(allocation != NULL);
    return allocation;
}
static void kfree_data(void *data, size_t length) {
    CHECK(data == allocation && length == allocation_size);
    CHECK(qrtr_lock == 0 && glink_lock == 0);
    free(data); allocation = NULL; frees++;
}
static bool glink_put(const void *first, uint32_t first_length, const void *second, uint32_t second_length) {
    CHECK(glink_lock == 1 && qrtr_lock == 0);
    CHECK(first_length >= sizeof(struct glink_message));
    const struct glink_message *header = first;
    put_calls++;
    if (!room) return false;
    CHECK(first_length + second_length <= sizeof(wire));
    memcpy(wire, first, first_length);
    if (second_length) { CHECK(second != NULL); memcpy(wire + first_length, second, second_length); }
    wire_length = first_length + second_length;
    if (header->command == GLINK_INTENT_REQUEST) requests++;
    return true;
}
static void begin(const char *name) {
    case_name = name;
    CHECK(allocation == NULL && glink_lock == 0 && qrtr_lock == 0);
    memset(&glink, 0, sizeof(glink));
    memset(wire, 0xa5, sizeof(wire));
    glink.up = glink.open = true; glink.ours_size = 16384;
    put_calls = allocations = frees = requests = wire_length = 0;
    room = true; allocation_failure = false; closing = NULL;
    qrtr_out = 0; qrtr_peer_known = false; qrtr_peer = 0;
    clock_us += 1000000;
}
static void pass(void) {
    CHECK(allocation == NULL && glink_lock == 0 && qrtr_lock == 0);
    printf("PASS %s\n", case_name); passed++;
}
static void intent(unsigned i, uint32_t id, uint32_t size, bool in_use) {
    glink.their_intents[i].there = true;
    glink.their_intents[i].id = id;
    glink.their_intents[i].size = size;
    glink.their_intents[i].in_use = in_use;
}
static struct qrtr_header header(void) {
    struct qrtr_header value;
    CHECK(wire_length >= 16 + sizeof(value));
    memcpy(&value, wire + 16, sizeof(value));
    return value;
}
int main(void) {
    static const unsigned char payload[] = {0x11, 0x22, 0x33, 0x44, 0x55};
    for (unsigned i = 0; i < 4; i++) {
        begin("disconnected, unopened, broken or replaced GLINK returns immediately");
        if (i == 0) glink.up = false;
        if (i == 1) glink.open = false;
        if (i == 2) glink.broken = true;
        /* Another sender may pump CLOSE/OPEN after the owner's ready check. */
        if (i == 3) glink.loc_channel_replaced = true;
        CHECK(glink_try_send(payload, sizeof(payload)) == ENOTCONN);
        CHECK(put_calls == 0); pass();
    }
    begin("oversized GLINK payload rejected before intent selection");
    glink.ours_size = 1024;
    CHECK(glink_try_send(payload, 1024) == EMSGSIZE && put_calls == 0); pass();

    begin("missing intent requests are throttled at exactly 100ms");
    CHECK(glink_try_send(payload, sizeof(payload)) == EAGAIN && requests == 1);
    CHECK(glink_try_send(payload, sizeof(payload)) == EAGAIN && requests == 1);
    clock_us += 99999;
    CHECK(glink_try_send(payload, sizeof(payload)) == EAGAIN && requests == 1);
    clock_us++;
    CHECK(glink_try_send(payload, sizeof(payload)) == EAGAIN && requests == 2);
    struct glink_message request; memcpy(&request, wire, sizeof(request));
    CHECK(request.command == GLINK_INTENT_REQUEST && request.param1 == GLINK_US && request.param2 == sizeof(payload)); pass();

    begin("failed intent request does not start the throttle window");
    room = false;
    CHECK(glink_try_send(payload, sizeof(payload)) == EAGAIN && put_calls == 1 && requests == 0);
    room = true;
    CHECK(glink_try_send(payload, sizeof(payload)) == EAGAIN && put_calls == 2 && requests == 1); pass();

    begin("a busy fitting intent is retained without redundant request");
    intent(0, 7, 128, true);
    CHECK(glink_try_send(payload, sizeof(payload)) == EAGAIN && put_calls == 0);
    CHECK(glink.their_intents[0].in_use); pass();

    begin("no queue room leaves fitting intent available for retry");
    intent(0, 8, 128, false); room = false;
    CHECK(glink_try_send(payload, sizeof(payload)) == EAGAIN && put_calls == 1);
    CHECK(!glink.their_intents[0].in_use);
    room = true;
    CHECK(glink_try_send(payload, sizeof(payload)) == 0 && glink.their_intents[0].in_use); pass();

    begin("smallest free fitting intent is consumed only on success");
    intent(0, 50, 256, false); intent(1, 51, 32, false); intent(2, 52, 16, true); intent(3, 53, 4, false);
    CHECK(glink_try_send(payload, sizeof(payload)) == 0);
    struct { struct glink_message message; uint32_t size, left; } data_header;
    memcpy(&data_header, wire, sizeof(data_header));
    CHECK(data_header.message.command == GLINK_DATA && data_header.message.param1 == GLINK_US);
    CHECK(data_header.message.param2 == 51 && data_header.size == sizeof(payload) && data_header.left == 0);
    CHECK(memcmp(wire + sizeof(data_header), payload, sizeof(payload)) == 0);
    CHECK(!glink.their_intents[0].in_use && glink.their_intents[1].in_use && glink.their_intents[2].in_use && !glink.their_intents[3].in_use); pass();

    begin("QRTR rejects null, empty and oversized payload without allocation");
    CHECK(qrtr_try_out_packet(QRTR_DATA, 1, 0, 75, NULL, 1) == EMSGSIZE);
    CHECK(qrtr_try_out_packet(QRTR_DATA, 1, 0, 75, payload, 0) == EMSGSIZE);
    CHECK(qrtr_try_out_packet(QRTR_DATA, 1, 0, 75, payload, HAKIOS_QRTR_MAX + 1) == EMSGSIZE);
    CHECK(allocations == 0 && put_calls == 0); pass();

    begin("Z_NOWAIT allocation failure is retryable and never sends");
    allocation_failure = true;
    CHECK(qrtr_try_out_packet(QRTR_DATA, 1, 0, 75, payload, sizeof(payload)) == EAGAIN);
    CHECK(allocations == 1 && frees == 0 && put_calls == 0 && qrtr_out == 0); pass();

    begin("QRTR v1 header preserves endpoints and zero pads payload");
    intent(0, 9, 1024, false);
    CHECK(qrtr_try_out_packet(QRTR_DATA, 0x4011, 0, 75, payload, sizeof(payload)) == 0);
    struct qrtr_header h = header();
    CHECK(h.version == 1 && h.type == QRTR_DATA && h.from_node == QRTR_US && h.from_port == 0x4011);
    CHECK(h.confirm == 0 && h.size == sizeof(payload) && h.to_node == 0 && h.to_port == 75);
    CHECK(wire_length == 16 + sizeof(h) + 8);
    CHECK(memcmp(wire + 16 + sizeof(h), payload, sizeof(payload)) == 0);
    for (unsigned i = sizeof(payload); i < 8; i++) CHECK(wire[16 + sizeof(h) + i] == 0);
    CHECK(allocations == 1 && frees == 1 && qrtr_out == 1); pass();

    begin("QRTR failure frees temporary packet and does not count output");
    intent(0, 9, 1024, false); room = false;
    CHECK(qrtr_try_out_packet(QRTR_DATA, 1, 0, 75, payload, sizeof(payload)) == EAGAIN);
    CHECK(allocations == 1 && frees == 1 && qrtr_out == 0 && !glink.their_intents[0].in_use); pass();

    begin("public try_send validates local port and size before allocation");
    struct hakios_qrtr_port port = {0};
    CHECK(qrtr_try_send(NULL, 0, 75, payload, sizeof(payload)) == EINVAL);
    CHECK(qrtr_try_send(&port, 0, 75, payload, sizeof(payload)) == EINVAL);
    port.number = 0x4012;
    CHECK(qrtr_try_send(&port, 0, 75, payload, (size_t)HAKIOS_QRTR_MAX + 1) == EINVAL);
    CHECK(allocations == 0);
    intent(0, 11, 1024, false);
    CHECK(qrtr_try_send(&port, 0, 75, payload, sizeof(payload)) == 0);
    h = header(); CHECK(h.from_port == 0x4012 && h.to_node == 0 && h.to_port == 75); pass();

    begin("null and already closed ports do nothing");
    port.number = 0;
    qrtr_close_nowait(NULL); qrtr_close_nowait(&port);
    CHECK(allocations == 0 && put_calls == 0); pass();

    begin("unknown peer closes local port without network traffic");
    port.number = 0x4013;
    qrtr_close_nowait(&port);
    CHECK(port.number == 0 && allocations == 0 && put_calls == 0); pass();

    begin("known node-zero peer receives best-effort DEL_CLIENT after local close");
    port.number = 0x4014; closing = &port;
    qrtr_peer_known = true; qrtr_peer = 0; intent(0, 12, 1024, false);
    qrtr_close_nowait(&port);
    CHECK(port.number == 0 && qrtr_out == 1 && allocations == 1 && frees == 1);
    h = header();
    CHECK(h.type == QRTR_DEL_CLIENT && h.from_port == 0x4014 && h.to_node == 0 && h.to_port == QRTR_CONTROL);
    struct qrtr_control control; memcpy(&control, wire + 16 + sizeof(h), sizeof(control));
    CHECK(control.command == QRTR_DEL_CLIENT && control.words[0] == QRTR_US && control.words[1] == 0x4014);
    CHECK(control.words[2] == 0 && control.words[3] == 0); pass();

    for (unsigned i = 0; i < 3; i++) {
        begin("send failure cannot prevent local-port close");
        port.number = 0x4015; closing = &port; qrtr_peer_known = true;
        intent(0, 12, 1024, false);
        if (i == 0) allocation_failure = true;
        if (i == 1) room = false;
        if (i == 2) glink.up = false;
        qrtr_close_nowait(&port);
        CHECK(port.number == 0 && qrtr_out == 0 && !glink.their_intents[0].in_use);
        CHECK(allocations == 1 && frees == (i == 0 ? 0u : 1u)); pass();
    }
    printf("LOC transport: %u host regression cases passed\n", passed);
    return 0;
}
'''


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source', type=Path, default=SOURCE)
    parser.add_argument('--cc', default='clang')
    args = parser.parse_args()
    compiler = shutil.which(args.cc)
    if not compiler:
        parser.error(f'compiler not found: {args.cc}')
    try:
        generated = PRELUDE + production(args.source.read_text(encoding='utf-8')) + HARNESS
        with tempfile.TemporaryDirectory(prefix='loc-transport-test-') as tmp:
            directory = Path(tmp)
            source = directory / 'transport.c'
            source.write_text(generated, encoding='utf-8')
            binary = directory / 'transport'
            subprocess.run([compiler, '-std=c11', '-O1', '-g', '-Wall', '-Wextra', '-Werror',
                            '-fsanitize=address,undefined', str(source), '-o', str(binary)], check=True, timeout=30)
            subprocess.run([str(binary)], check=True, timeout=10)
        print('Production functions tested: ' + ', '.join(NAMES))
        return 0
    except (OSError, ValueError, subprocess.CalledProcessError, subprocess.TimeoutExpired) as exc:
        print(f'LOC transport regression FAILED: {exc}')
        return 1


if __name__ == '__main__':
    raise SystemExit(main())
