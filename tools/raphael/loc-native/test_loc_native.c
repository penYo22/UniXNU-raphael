/* SPDX-License-Identifier: BSD-2-Clause */
#include "loc_native.h"
#include "loc_darwin.h"
#include "../../../xnu/patches-11215/sweet_loc_protocol.h"
#include <assert.h>
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

static atomic_uint checks;
#define CHECK(c) do { checks++; if (!(c)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c); abort(); } } while (0)
static size_t field(uint8_t *p, unsigned tag, const void *value, unsigned width) {
    p[0] = (uint8_t)tag; sl_w16(p + 1, (uint16_t)width); memcpy(p + 3, value, width); return width + 3;
}
static size_t position_packet(uint8_t *p, uint8_t session, uint32_t technology, bool optional) {
    uint8_t value[8]; size_t n = 7;
    p[0] = 4; sl_w16(p + 1, 0); sl_w16(p + 3, 0x24);
    sl_w32(value, 0); n += field(p + n, 1, value, 4);
    n += field(p + n, 2, &session, 1);
    double coordinate = 12.25; uint64_t bits;
    memcpy(&bits, &coordinate, 8); sl_w64(value, bits); n += field(p + n, 0x10, value, 8);
    coordinate = -45.5; memcpy(&bits, &coordinate, 8); sl_w64(value, bits); n += field(p + n, 0x11, value, 8);
    sl_w32(value, technology); n += field(p + n, 0x23, value, 4);
    if (optional) {
        float uncertainty = 3.5f; uint32_t fbits; memcpy(&fbits, &uncertainty, 4);
        sl_w32(value, fbits); n += field(p + n, 0x12, value, 4);
        sl_w64(value, UINT64_C(1760000000123)); n += field(p + n, 0x25, value, 8);
    }
    sl_w16(p + 5, (uint16_t)(n - 7)); return n;
}
static size_t response_packet(uint8_t *p, const struct sl_action *action, uint16_t result, uint16_t error) {
    p[0] = 2; sl_w16(p + 1, action->txn); sl_w16(p + 3, action->message); sl_w16(p + 5, 7);
    p[7] = 2; sl_w16(p + 8, 4); sl_w16(p + 10, result); sl_w16(p + 12, error); return 14;
}
static size_t status_text(char *p, size_t capacity, const struct ln_status *s) {
    int n = snprintf(p, capacity,
        "format=%u configured=%u ready=%u pending=%u state=%u outcome=%u generation=%u "
        "session=%u endpoint_known=%u node=%u port=%u start_accepted=%u gnss_fix=%u stop_acked=%u "
        "session_status=%u send_error=%u qmi_error=%u stop_error=%u malformed=%u ignored=%u records=%u dropped=%u "
        "engine_indications=%u engine_state=%u sv_indications=%u sv_total=%u sv_search=%u sv_track=%u intermediate_indications=%u "
        "reject_source=%u reject_deadline=%u reject_malformed=%u reject_other=%u "
        "reject_last_reason=%u reject_last_flag=%u reject_last_transaction=%u reject_last_message=%u "
        "reject_last_length=%u reject_last_node=%u reject_last_port=%u\n",
        s->format, s->configured, s->ready, s->pending, s->state, s->outcome, s->generation,
        s->session, s->endpoint_known, s->node, s->port, s->start_accepted, s->gnss_fix, s->stop_acked,
        s->session_status, s->send_error, s->qmi_error, s->stop_error, s->malformed, s->ignored, s->records, s->dropped,
        s->engine_indications, s->engine_state, s->sv_indications, s->sv_total, s->sv_search, s->sv_track,
        s->intermediate_indications,
        s->reject_source, s->reject_deadline, s->reject_malformed, s->reject_other,
        s->reject_last_reason, s->reject_last_flag, s->reject_last_transaction, s->reject_last_message,
        s->reject_last_length, s->reject_last_node, s->reject_last_port);
    CHECK(n > 0 && (size_t)n < capacity); return (size_t)n;
}
enum mode { NORMAL, EARLY, NO_START, NO_STOP, FOREIGN, SNAP_GEN, DROPPED, FAIL_ACK,
    STUCK, CLEANUP_FAIL, GEN_CONFLICT, STALE_TIME, FUTURE_TIME, STATUS_RACE,
    READ_FAIL, REPLAY, MUTATE, FINAL_READ_FAIL, NON_SAT, FROZEN_CLOCK,
    PENDING_NO_BEGIN, PENDING_OTHER, GEN_RETURN, TERMINAL_DRIFT, INITIAL_BUSY, INITIAL_UNREADY, CLEANUP_RETURN };
struct fixture_record { uint8_t packet[LN_MAX_PACKET]; size_t length; uint64_t received_ms; };
struct mock {
    enum mode mode; struct sl_client kernel; uint32_t initial_generation;
    struct fixture_record records[4]; unsigned count, phase, starts, stops, reads;
    uint64_t now; bool active, cleaned;
    unsigned cleanup_wait_polls; /* Optional delayed cleanup for abort tests. */
};
static uint32_t next_generation(uint32_t g) { return g == UINT32_MAX ? 1 : g + 1; }
static void save_packet(struct mock *m, const uint8_t *p, size_t n) {
    CHECK(m->count < 4); struct fixture_record *r = &m->records[m->count++];
    memcpy(r->packet, p, n); r->length = n; r->received_ms = m->now;
}
static void ack_kernel(struct mock *m) {
    struct sl_action action; uint8_t packet[32];
    CHECK(sl_prepare(&m->kernel, m->now, &action)); sl_sent(&m->kernel, &action, m->now);
    size_t n = response_packet(packet, &action, 0, 0);
    CHECK(sl_receive(&m->kernel, 0, 17, packet, n, m->now)); save_packet(m, packet, n);
}
static void complete_kernel(struct mock *m) {
    uint8_t packet[128];
    m->kernel.generation = m->initial_generation;
    sl_begin(&m->kernel, m->now, 1); sl_server(&m->kernel, true, 16, 2, 0, 0, 17, m->now);
    ack_kernel(m); /* registration */
    if (m->mode == EARLY || m->mode == MUTATE) {
        struct sl_action action;
        CHECK(sl_prepare(&m->kernel, m->now, &action)); sl_sent(&m->kernel, &action, m->now);
        size_t n = position_packet(packet, m->kernel.session, 1, true);
        CHECK(sl_receive(&m->kernel, 0, 17, packet, n, m->now)); save_packet(m, packet, n);
        n = response_packet(packet, &action, 0, 0);
        CHECK(sl_receive(&m->kernel, 0, 17, packet, n, m->now)); save_packet(m, packet, n);
    } else {
        ack_kernel(m); /* start */
        size_t n = position_packet(packet, m->kernel.session, m->mode == NON_SAT ? 2 : 1, true);
        CHECK(sl_receive(&m->kernel, 0, 17, packet, n, m->now)); save_packet(m, packet, n);
    }
    ack_kernel(m); /* stop */
    CHECK(m->kernel.state == SL_DONE);
}
static unsigned visible_count(const struct mock *m) {
    if ((m->mode == EARLY || m->mode == MUTATE || m->mode == GEN_RETURN) && m->phase < 2) return m->phase + 2;
    if (m->mode == STUCK || m->mode == CLEANUP_FAIL || m->mode == FROZEN_CLOCK || m->mode == CLEANUP_RETURN) return 2;
    return m->count;
}
static int mock_status(void *opaque, void *out, size_t capacity, size_t *length) {
    struct mock *m = opaque; m->reads++;
    if (m->active && (m->mode == READ_FAIL || (m->mode == FINAL_READ_FAIL && m->reads >= 5))) return EIO;
    struct ln_status s = { .format = 2, .configured = 1, .ready = 1,
        .generation = m->initial_generation, .session = (uint8_t)m->initial_generation };
    if (m->active) {
        s.generation = m->kernel.generation; s.session = m->kernel.session;
        s.state = m->kernel.state; s.outcome = m->kernel.outcome;
        s.endpoint_known = 1; s.port = 17; s.start_accepted = m->kernel.start_accepted;
        s.gnss_fix = m->kernel.satellite; s.stop_acked = m->kernel.stop_acked;
        s.records = visible_count(m);
        if ((m->mode == EARLY || m->mode == MUTATE || m->mode == GEN_RETURN) && m->phase < 2) {
            s.state = m->phase ? LN_STOP_WAIT : LN_START_WAIT; s.stop_acked = 0;
            s.start_accepted = m->phase != 0; s.gnss_fix = s.start_accepted;
        }
        if (m->mode == STUCK || m->mode == CLEANUP_FAIL || m->mode == FROZEN_CLOCK || m->mode == CLEANUP_RETURN) {
            bool terminal = m->cleaned;
            if (terminal && m->cleanup_wait_polls) { m->cleanup_wait_polls--; terminal = false; }
            s.state = terminal ? LN_DONE : LN_RUNNING; s.outcome = LN_STOPPED;
            s.gnss_fix = 0; s.stop_acked = 0;
        }
        if (m->mode == GEN_CONFLICT) { s.generation = next_generation(s.generation); s.session = (uint8_t)s.generation; s.state = LN_RUNNING; }
        if (m->mode == DROPPED) s.dropped = 1;
        if (m->mode == STATUS_RACE) s.ready = m->reads & 1u;
        if (m->mode == TERMINAL_DRIFT && m->reads >= 5) s.state = LN_RUNNING;
        if (m->mode == PENDING_NO_BEGIN || m->mode == PENDING_OTHER ||
            (m->mode == GEN_RETURN && m->phase) || (m->mode == CLEANUP_RETURN && m->stops)) {
            s.generation = m->initial_generation; s.session = (uint8_t)s.generation;
            s.state = LN_OFF; s.pending = m->cleaned ? 0 : m->mode == PENDING_OTHER ? 2 : 1;
        }
    } else {
        if (m->mode == INITIAL_BUSY) s.state = LN_RUNNING;
        if (m->mode == INITIAL_UNREADY) s.ready = 0;
    }
    *length = status_text(out, capacity, &s); return 0;
}
static int mock_snapshot(void *opaque, void *out, size_t capacity, size_t *length) {
    struct mock *m = opaque; uint8_t *p = out; size_t offset = 24; unsigned emitted = 0;
    CHECK(capacity >= LN_MAX_SNAPSHOT);
    uint32_t gen = m->kernel.generation;
    sl_w32(p, SL_SNAPSHOT_MAGIC); sl_w32(p + 4, 1);
    sl_w32(p + 8, m->mode == SNAP_GEN ? next_generation(gen) : m->mode == REPLAY ? m->initial_generation : gen);
    sl_w32(p + 16, m->mode == DROPPED ? 1 : 0);
    for (unsigned i = 0; i < visible_count(m); i++) {
        const struct fixture_record *r = &m->records[i];
        if ((m->mode == NO_START && i == 1) || (m->mode == NO_STOP && i == 3)) continue;
        sl_w32(p + offset, emitted + 1); sl_w32(p + offset + 4, gen);
        sl_w32(p + offset + 8, m->mode == FOREIGN ? 1 : 0); sl_w32(p + offset + 12, 17);
        sl_w32(p + offset + 16, m->kernel.session); sl_w32(p + offset + 20, (uint32_t)r->length);
        uint64_t received = m->mode == STALE_TIME ? 999 : m->mode == FUTURE_TIME ? m->now + 1 : r->received_ms;
        if (m->mode == MUTATE && m->phase && !i) received++;
        sl_w64(p + offset + 24, received); offset += 32;
        memcpy(p + offset, r->packet, r->length);
        if (m->mode == FAIL_ACK && i == 1) { sl_w16(p + offset + 10, 1); sl_w16(p + offset + 12, 42); }
        offset += r->length; emitted++;
    }
    sl_w32(p + 12, emitted); sl_w32(p + 20, (uint32_t)offset); *length = offset; return 0;
}
static int mock_control(void *opaque, unsigned seconds) {
    struct mock *m = opaque;
    if (seconds) { m->starts++; m->active = true; complete_kernel(m); }
    else { m->stops++; if (m->mode == CLEANUP_FAIL) return EIO; m->cleaned = true; }
    return 0;
}
static uint64_t mock_now(void *opaque) { return ((struct mock *)opaque)->now; }
static int mock_sleep(void *opaque, unsigned milliseconds) {
    struct mock *m = opaque; if (m->mode != FROZEN_CLOCK) m->now += milliseconds; m->phase++; return 0;
}
static struct ln_backend backend(struct mock *m, enum mode mode, uint32_t initial) {
    memset(m, 0, sizeof(*m)); m->mode = mode; m->now = 1000; m->initial_generation = initial;
    struct ln_backend b = { m, mock_status, mock_snapshot, mock_control, mock_now, mock_sleep, true };
    return b;
}
static void parser_tests(void) {
    struct ln_status s = {.format=2, .configured=1, .ready=1}, parsed;
    char text[LN_MAX_STATUS]; size_t n = status_text(text, sizeof(text), &s);
    CHECK(!ln_parse_status(text, n, &parsed)); CHECK(parsed.ready == 1);
    CHECK(!ln_parse_status(text, n + 1, &parsed));
    char bad[LN_MAX_STATUS]; memcpy(bad, text, n); memcpy(bad + n, " ready=1", 8);
    CHECK(ln_parse_status(bad, n + 8, &parsed) == EINVAL); CHECK(!parsed.ready);
    memcpy(bad, text, n); bad[7] = '1'; CHECK(ln_parse_status(bad, n, &parsed) == EINVAL);
    CHECK(ln_parse_status(text, 0, &parsed) == EINVAL); CHECK(ln_parse_status(text, LN_MAX_STATUS + 1, &parsed) == EINVAL);
    CHECK(ln_parse_status("format=4294967296", 17, &parsed) == EINVAL);
    CHECK(ln_parse_status(text, n - 11, &parsed) == EINVAL);
    uint8_t p[LN_MAX_PACKET]; struct ln_position pos;
    n = position_packet(p, 0, 1, false);
    CHECK(!ln_decode_position(p, n, 0, &pos)); CHECK(pos.valid && pos.satellite_used && !pos.has_utc && !pos.has_uncertainty);
    CHECK(pos.latitude == 12.25 && pos.longitude == -45.5);
    CHECK(ln_decode_position(p, n, 1, &pos) == EINVAL); CHECK(!pos.valid && pos.latitude == 0);
    for (size_t i = 0; i < n; i++) CHECK(ln_decode_position(p, i, 0, &pos) != 0);
    n = position_packet(p, 0, 1, true);
    CHECK(!ln_decode_position(p, n, 0, &pos)); CHECK(pos.utc_ms == UINT64_C(1760000000123) && pos.horizontal_uncertainty_m == 3.5f);
    p[n++] = 0xfe; p[n++] = 0; p[n++] = 0; sl_w16(p + 5, (uint16_t)(n - 7));
    CHECK(!ln_decode_position(p, n, 0, &pos));
    p[n++] = 0xfe; p[n++] = 0; p[n++] = 0; sl_w16(p + 5, (uint16_t)(n - 7));
    CHECK(ln_decode_position(p, n, 0, &pos) == EINVAL);
    const uint64_t invalid_latitudes[] = {UINT64_C(0x7ff8000000000000), UINT64_C(0x7ff0000000000000), UINT64_C(0x4056c00000000000)};
    for (size_t i = 0; i < sizeof(invalid_latitudes)/sizeof(invalid_latitudes[0]); i++) {
        n = position_packet(p, 0, 1, true); sl_w64(p + 21, invalid_latitudes[i]);
        CHECK(ln_decode_position(p, n, 0, &pos) == EINVAL); /* NaN, infinity, 91 */
    }
    n = position_packet(p, 0, 1, true); sl_w64(p + 32, UINT64_C(0x4066a00000000000));
    CHECK(ln_decode_position(p, n, 0, &pos) == EINVAL); /* longitude 181 */
    const uint32_t invalid_uncertainties[] = {UINT32_C(0xbf800000), UINT32_C(0x7f800000), UINT32_C(0x7fc00000)};
    for (size_t i = 0; i < sizeof(invalid_uncertainties)/sizeof(invalid_uncertainties[0]); i++) {
        n = position_packet(p, 0, 1, true); sl_w32(p + 50, invalid_uncertainties[i]);
        CHECK(ln_decode_position(p, n, 0, &pos) == EINVAL);
    }
    n = position_packet(p, 0, 1, true); sl_w32(p + 50, UINT32_C(0x80000000));
    CHECK(!ln_decode_position(p, n, 0, &pos)); /* negative zero uncertainty is nonnegative */
    n = position_packet(p, 0, 1, true); n += field(p + n, 2, (uint8_t[]){0}, 1); sl_w16(p + 5, (uint16_t)(n - 7));
    CHECK(ln_decode_position(p, n, 0, &pos) == EINVAL); /* known duplicate */
    n = position_packet(p, 0, 1, true); p[11] = 0; /* status remains zero */
    p[19] = 7; CHECK(ln_decode_position(p, n, 0, &pos) == EINVAL); /* known width */
    struct mock m; struct ln_backend b = backend(&m, NORMAL, 255); CHECK(!b.control(&m, 1));
    uint8_t raw[LN_MAX_SNAPSHOT]; size_t bytes; struct ln_snapshot snap;
    CHECK(!mock_snapshot(&m, raw, sizeof(raw), &bytes)); CHECK(!ln_parse_snapshot(raw, bytes, &snap));
    CHECK(snap.count == 4 && snap.records[0].node == 0 && snap.records[0].session == 0);
    for (size_t i = 0; i < bytes; i++) CHECK(ln_parse_snapshot(raw, i, &snap) != 0);
    raw[0] ^= 1; CHECK(ln_parse_snapshot(raw, bytes, &snap) == EINVAL); CHECK(snap.count == 0); raw[0] ^= 1;
    size_t record_offsets[4], offset = 24;
    for (unsigned i = 0; i < 4; i++) { record_offsets[i] = offset; offset += 32 + m.records[i].length; }
    const uint32_t sequences[] = {UINT32_MAX - 1, UINT32_MAX, 1, 2};
    for (unsigned i = 0; i < 4; i++) sl_w32(raw + record_offsets[i], sequences[i]);
    CHECK(!ln_parse_snapshot(raw, bytes, &snap)); /* sequence wrap skips zero */
    sl_w32(raw + record_offsets[2], 2); CHECK(ln_parse_snapshot(raw, bytes, &snap) == EINVAL);
    sl_w32(raw + record_offsets[2], 1);
    sl_w32(raw + record_offsets[2] + 8, 9); CHECK(ln_parse_snapshot(raw, bytes, &snap) == EINVAL);
    sl_w32(raw + record_offsets[2] + 8, 0);
    sl_w32(raw + record_offsets[2] + 12, 0); CHECK(ln_parse_snapshot(raw, bytes, &snap) == EINVAL);
    sl_w32(raw + record_offsets[2] + 12, 17);
    sl_w32(raw + 12, 9); CHECK(ln_parse_snapshot(raw, bytes, &snap) == EINVAL);
}
static void session_tests(void) {
    struct mock m; struct ln_result r; struct ln_backend b;
    const enum mode success[] = {NORMAL, EARLY};
    const uint32_t initial[] = {0, 255, UINT32_MAX};
    for (size_t i = 0; i < sizeof(success)/sizeof(success[0]); i++) for (size_t j = 0; j < sizeof(initial)/sizeof(initial[0]); j++) {
        b = backend(&m, success[i], initial[j]); CHECK(!ln_run_session(&b, 1, &r));
        CHECK(r.verified && r.cleanup_confirmed && r.start_ack && r.stop_ack && r.final_position);
        CHECK(r.position.latitude == 12.25 && r.position.has_utc && r.generation == next_generation(initial[j]));
        CHECK(m.starts == 1 && !m.stops); /* terminal proof does not issue redundant STOP */
    }
    const enum mode failures[] = {NO_START, NO_STOP, FOREIGN, SNAP_GEN, DROPPED, FAIL_ACK,
        STUCK, CLEANUP_FAIL, GEN_CONFLICT, STALE_TIME, FUTURE_TIME, STATUS_RACE, READ_FAIL,
        REPLAY, MUTATE, FINAL_READ_FAIL, NON_SAT, FROZEN_CLOCK,
        PENDING_NO_BEGIN, PENDING_OTHER, GEN_RETURN, TERMINAL_DRIFT, CLEANUP_RETURN};
    for (size_t i = 0; i < sizeof(failures)/sizeof(failures[0]); i++) {
        b = backend(&m, failures[i], 9); CHECK(ln_run_session(&b, 1, &r) != 0);
        CHECK(!r.verified && !r.position.valid && r.position.latitude == 0 && r.position.utc_ms == 0);
        CHECK(m.starts == 1);
        if (failures[i] == GEN_CONFLICT || failures[i] == SNAP_GEN || failures[i] == REPLAY || failures[i] == READ_FAIL ||
            failures[i] == PENDING_OTHER || failures[i] == GEN_RETURN || failures[i] == TERMINAL_DRIFT)
            CHECK(!m.stops);
        if (failures[i] == CLEANUP_FAIL) CHECK(!r.cleanup_confirmed && r.cleanup_error == EIO && m.stops == 1);
        if (failures[i] == STUCK || failures[i] == FROZEN_CLOCK || failures[i] == PENDING_NO_BEGIN)
            CHECK(r.cleanup_confirmed && m.stops == 1);
        if (failures[i] == DROPPED) CHECK(r.dropped == 1);
        if (failures[i] == CLEANUP_RETURN) CHECK(!r.cleanup_confirmed && r.cleanup_error == EBUSY && m.stops == 1);
    }
    b = backend(&m, INITIAL_BUSY, 0); CHECK(ln_run_session(&b, 1, &r) == EBUSY); CHECK(!m.starts);
    b = backend(&m, INITIAL_UNREADY, 0); CHECK(ln_run_session(&b, 1, &r) == ENXIO); CHECK(!m.starts);
    b = backend(&m, NORMAL, 0); b.exclusive_owner = false;
    CHECK(ln_run_session(&b, 1, &r) == EPERM); CHECK(!m.starts);
    b = backend(&m, NORMAL, 0); CHECK(ln_run_session(&b, 0, &r) == EINVAL); CHECK(!m.starts);
    CHECK(ln_run_session(&b, 301, &r) == EINVAL); CHECK(!m.starts);
    CHECK(ln_run_session(NULL, 1, &r) == EINVAL);
#ifndef __APPLE__
    struct ln_darwin context;
    CHECK(ln_darwin_open(&context, &b) == ENOTSUP); CHECK(context.lock_fd == -1 && !b.control && !b.exclusive_owner);
    CHECK(!ln_darwin_close(&context, &b));
#endif
}
struct native_abort_probe {
    struct mock *mock;
    unsigned calls, trigger, reads_at_call[8];
    int error;
};
static int native_abort_probe_check(void *opaque) {
    struct native_abort_probe *p = opaque;
    if (p->calls < sizeof(p->reads_at_call) / sizeof(p->reads_at_call[0]))
        p->reads_at_call[p->calls] = p->mock->reads;
    p->calls++;
    return p->trigger && p->calls >= p->trigger ? p->error : 0;
}
static void native_absent_position(const struct ln_result *r) {
    CHECK(!r->verified && !r->position.valid && !r->position.has_utc && !r->position.has_uncertainty);
    CHECK(!r->position.satellite_used && !r->position.session_status);
    CHECK(r->position.latitude == 0 && r->position.longitude == 0 && r->position.utc_ms == 0);
    CHECK(r->position.horizontal_uncertainty_m == 0);
}
static void native_abort_tests(void) {
    struct mock m; struct ln_backend b; struct ln_result r;
    struct native_abort_probe p;
    const int errors[] = {ECANCELED, ETIMEDOUT, EBUSY, EIO, -ECANCELED};
    for (size_t i = 0; i < sizeof(errors) / sizeof(errors[0]); i++) {
        for (unsigned trigger = 1; trigger <= 2; trigger++) {
            b = backend(&m, NORMAL, 9);
            p = (struct native_abort_probe){.mock = &m, .trigger = trigger, .error = errors[i]};
            memset(&r, 0xa5, sizeof(r));
            CHECK(ln_run_session_with_abort(&b, 1, native_abort_probe_check, &p, &r) ==
                (errors[i] > 0 ? errors[i] : EIO));
            CHECK(p.calls == trigger && m.reads == trigger - 1);
            CHECK(p.reads_at_call[0] == 0 && (trigger == 1 || p.reads_at_call[1] == 1));
            CHECK(!m.starts && !m.stops && !r.generation);
            CHECK(!r.cleanup_confirmed && !r.cleanup_error);
            native_absent_position(&r);
        }
    }
    b = backend(&m, NORMAL, 9);
    p = (struct native_abort_probe){.mock = &m, .trigger = 1, .error = ECANCELED};
    CHECK(ln_run_session_with_abort(NULL, 1, native_abort_probe_check, &p, &r) == EINVAL);
    CHECK(ln_run_session_with_abort(&b, 0, native_abort_probe_check, &p, &r) == EINVAL);
    CHECK(ln_run_session_with_abort(&b, 1, native_abort_probe_check, &p, NULL) == EINVAL);
    b.exclusive_owner = false;
    CHECK(ln_run_session_with_abort(&b, 1, native_abort_probe_check, &p, &r) == EPERM);
    CHECK(!p.calls && !m.reads && !m.starts && !m.stops);

    const struct {
        enum mode mode; unsigned trigger; int error; unsigned stops; bool cleaned; int cleanup_error;
    } active[] = {
        {STUCK, 3, ECANCELED, 1, true, 0},
        {STUCK, 4, ECANCELED, 1, true, 0},
        {STUCK, 3, ETIMEDOUT, 1, true, 0},
        {STUCK, 3, EBUSY, 1, true, 0},
        {STUCK, 3, -ECANCELED, 1, true, 0},
        {PENDING_NO_BEGIN, 3, ECANCELED, 1, true, 0},
        {PENDING_NO_BEGIN, 4, ETIMEDOUT, 1, true, 0},
        {GEN_CONFLICT, 3, ECANCELED, 0, false, EBUSY},
        {PENDING_OTHER, 3, ECANCELED, 0, false, EBUSY},
        {GEN_RETURN, 4, ECANCELED, 0, false, EBUSY},
        {CLEANUP_FAIL, 3, ECANCELED, 1, false, EIO},
        {CLEANUP_FAIL, 3, ETIMEDOUT, 1, false, EIO},
        {CLEANUP_FAIL, 3, EBUSY, 1, false, EIO}
    };
    for (size_t i = 0; i < sizeof(active) / sizeof(active[0]); i++) {
        b = backend(&m, active[i].mode, 9);
        if (active[i].mode == STUCK) m.cleanup_wait_polls = 3;
        p = (struct native_abort_probe){.mock = &m, .trigger = active[i].trigger, .error = active[i].error};
        CHECK(ln_run_session_with_abort(&b, 1, native_abort_probe_check, &p, &r) ==
            (active[i].error > 0 ? active[i].error : EIO));
        CHECK(m.starts == 1 && m.stops == active[i].stops && r.generation == 10);
        CHECK(r.cleanup_confirmed == active[i].cleaned && r.cleanup_error == active[i].cleanup_error);
        CHECK(p.calls == active[i].trigger); /* No abort callback during cleanup. */
        if (active[i].mode == STUCK) CHECK(!m.cleanup_wait_polls && m.reads >= 6);
        native_absent_position(&r);
    }
    const enum mode cleanup_timeout[] = {STUCK, FROZEN_CLOCK};
    for (size_t i = 0; i < sizeof(cleanup_timeout) / sizeof(cleanup_timeout[0]); i++) {
        b = backend(&m, cleanup_timeout[i], 9); m.cleanup_wait_polls = 100;
        p = (struct native_abort_probe){.mock = &m, .trigger = 3, .error = ECANCELED};
        CHECK(ln_run_session_with_abort(&b, 1, native_abort_probe_check, &p, &r) == ECANCELED);
        CHECK(m.starts == 1 && m.stops == 1 && p.calls == 3 && m.reads >= 70);
        CHECK(!r.cleanup_confirmed && r.cleanup_error == ETIMEDOUT);
        native_absent_position(&r);
    }
    /* Calls 4 and 5 are respectively before cleanup and after its final read. */
    for (size_t i = 0; i < sizeof(errors) / sizeof(errors[0]); i++) {
        for (unsigned trigger = 4; trigger <= 5; trigger++) {
            b = backend(&m, NORMAL, 9);
            p = (struct native_abort_probe){.mock = &m, .trigger = trigger, .error = errors[i]};
            CHECK(ln_run_session_with_abort(&b, 1, native_abort_probe_check, &p, &r) ==
                (errors[i] > 0 ? errors[i] : EIO));
            CHECK(p.calls == trigger && p.reads_at_call[trigger - 1] == trigger);
            CHECK(m.starts == 1 && !m.stops && m.reads == 5);
            CHECK(r.cleanup_confirmed && !r.cleanup_error && r.records_seen == 4);
            CHECK(r.start_ack && r.stop_ack && r.final_position);
            native_absent_position(&r);
        }
    }
    const enum mode native_failure[] = {READ_FAIL, GEN_CONFLICT};
    for (size_t i = 0; i < sizeof(native_failure) / sizeof(native_failure[0]); i++) {
        b = backend(&m, native_failure[i], 9);
        p = (struct native_abort_probe){.mock = &m, .trigger = 4, .error = ECANCELED};
        CHECK(ln_run_session_with_abort(&b, 1, native_abort_probe_check, &p, &r) ==
            (native_failure[i] == READ_FAIL ? EIO : EBUSY));
        CHECK(p.calls == 3 && m.starts == 1 && !m.stops);
        CHECK(r.cleanup_error == (native_failure[i] == READ_FAIL ? EIO : EBUSY));
        native_absent_position(&r);
    }
    const enum mode normal[] = {NORMAL, EARLY};
    for (size_t i = 0; i < sizeof(normal) / sizeof(normal[0]); i++) {
        b = backend(&m, normal[i], 9);
        p = (struct native_abort_probe){.mock = &m};
        CHECK(!ln_run_session_with_abort(&b, 1, native_abort_probe_check, &p, &r));
        CHECK(r.verified && r.position.valid && r.cleanup_confirmed && !r.cleanup_error);
        CHECK(p.calls == (normal[i] == NORMAL ? 5u : 7u));
    }
}
static void native_null_compat_tests(void) {
    for (unsigned mode = NORMAL; mode <= CLEANUP_RETURN; mode++) {
        struct mock old_mock, new_mock;
        struct ln_backend old_backend = backend(&old_mock, (enum mode)mode, 9);
        struct ln_backend new_backend = backend(&new_mock, (enum mode)mode, 9);
        struct ln_result old_result, new_result;
        int old_error = ln_run_session(&old_backend, 1, &old_result);
        int new_error = ln_run_session_with_abort(&new_backend, 1, NULL, &old_mock, &new_result);
        CHECK(old_error == new_error);
        CHECK(old_mock.starts == new_mock.starts && old_mock.stops == new_mock.stops);
        CHECK(old_mock.reads == new_mock.reads && old_mock.now == new_mock.now);
        CHECK(old_result.verified == new_result.verified && old_result.cleanup_confirmed == new_result.cleanup_confirmed);
        CHECK(old_result.start_ack == new_result.start_ack && old_result.stop_ack == new_result.stop_ack);
        CHECK(old_result.final_position == new_result.final_position && old_result.generation == new_result.generation);
        CHECK(old_result.records_seen == new_result.records_seen && old_result.dropped == new_result.dropped);
        CHECK(old_result.cleanup_error == new_result.cleanup_error);
        CHECK(old_result.position.valid == new_result.position.valid && old_result.position.has_utc == new_result.position.has_utc);
        CHECK(old_result.position.has_uncertainty == new_result.position.has_uncertainty &&
            old_result.position.satellite_used == new_result.position.satellite_used);
        CHECK(old_result.position.session_status == new_result.position.session_status && old_result.position.utc_ms == new_result.position.utc_ms);
        CHECK(old_result.position.latitude == new_result.position.latitude && old_result.position.longitude == new_result.position.longitude);
        CHECK(old_result.position.horizontal_uncertainty_m == new_result.position.horizontal_uncertainty_m);
    }
}
int main(void) {
    parser_tests(); session_tests(); native_abort_tests(); native_null_compat_tests();
    printf("loc-native: %u checks passed (mock/kernel-header contract only; no live GNSS or Apple provider)\n", checks);
    return 0;
}
