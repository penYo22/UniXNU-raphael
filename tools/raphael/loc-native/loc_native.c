/* SPDX-License-Identifier: BSD-2-Clause */
#include "loc_native.h"
#include <errno.h>
#include <float.h>
#include <limits.h>
#include <string.h>

_Static_assert(sizeof(double) == 8 && sizeof(float) == 4 && FLT_RADIX == 2 &&
    DBL_MANT_DIG == 53 && FLT_MANT_DIG == 24 && DBL_MAX_EXP == 1024 && FLT_MAX_EXP == 128,
    "LOC requires IEEE-sized binary floating point");
static uint16_t r16(const uint8_t *p) { return (uint16_t)(p[0] | (uint16_t)p[1] << 8); }
static uint32_t r32(const uint8_t *p) {
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}
static uint64_t r64(const uint8_t *p) { return r32(p) | (uint64_t)r32(p + 4) << 32; }
static uint32_t next32(uint32_t n) { return n == UINT32_MAX ? 1u : n + 1u; }
static bool busy(uint32_t state) { return state >= LN_LOOKUP && state <= LN_STOP_WAIT; }
static bool space(unsigned char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }
static int err(int e) { return e > 0 ? e : EIO; }
struct status_field { const char *name; size_t offset; };
#define SF(n) { #n, offsetof(struct ln_status, n) }
static const struct status_field status_fields[] = {
    SF(format), SF(configured), SF(ready), SF(pending), SF(state), SF(outcome),
    SF(generation), SF(session), SF(endpoint_known), SF(node), SF(port),
    SF(start_accepted), SF(gnss_fix), SF(stop_acked), SF(session_status),
    SF(send_error), SF(qmi_error), SF(stop_error), SF(malformed), SF(ignored),
    SF(records), SF(dropped), SF(engine_indications), SF(engine_state), SF(sv_indications),
    SF(sv_total), SF(sv_search), SF(sv_track), SF(intermediate_indications), SF(reject_source), SF(reject_deadline),
    SF(reject_malformed), SF(reject_other), SF(reject_last_reason), SF(reject_last_flag),
    SF(reject_last_transaction), SF(reject_last_message), SF(reject_last_length),
    SF(reject_last_node), SF(reject_last_port)
};
#undef SF
_Static_assert(sizeof(status_fields) / sizeof(status_fields[0]) < 64, "LOC status bitmap capacity");
int ln_parse_status(const void *data, size_t length, struct ln_status *out) {
    struct ln_status value = {0};
    const unsigned char *p = data;
    uint64_t seen = 0;
    const size_t fields = sizeof(status_fields) / sizeof(status_fields[0]);
    if (!out) return EINVAL;
    memset(out, 0, sizeof(*out));
    if (!data || !length || length > LN_MAX_STATUS) return EINVAL;
    if (p[length - 1] == 0) length--;
    for (size_t i = 0; i < length;) {
        while (i < length && space(p[i])) i++;
        if (i == length) break;
        size_t start = i;
        while (i < length && p[i] != '=' && !space(p[i])) i++;
        if (i == length || p[i] != '=') return EINVAL;
        size_t key_length = i - start, field = fields;
        for (size_t j = 0; j < fields; j++) {
            if (strlen(status_fields[j].name) == key_length &&
                !memcmp(p + start, status_fields[j].name, key_length)) { field = j; break; }
        }
        if (field == fields || field >= 64 || (seen & (UINT64_C(1) << field))) return EINVAL;
        seen |= UINT64_C(1) << field;
        i++;
        uint32_t number = 0;
        size_t digits = 0;
        while (i < length && !space(p[i])) {
            if (p[i] < '0' || p[i] > '9' || number > (UINT32_MAX - (p[i] - '0')) / 10u)
                return EINVAL;
            number = number * 10u + (p[i++] - '0'); digits++;
        }
        if (!digits) return EINVAL;
        memcpy((uint8_t *)&value + status_fields[field].offset, &number, sizeof(number));
    }
    if (seen != (UINT64_C(1) << fields) - 1 || value.format != 2 ||
        value.state > LN_FAILED || value.outcome > LN_POSITION_ERROR || value.pending > 2 ||
        value.session > 255 || value.records > LN_MAX_RECORDS || value.configured > 1 ||
        value.ready > 1 || value.endpoint_known > 1 || value.start_accepted > 1 ||
        value.gnss_fix > 1 || value.stop_acked > 1 || value.engine_state > 2 ||
        value.reject_last_reason > 4 || value.reject_last_flag > 255 ||
        value.reject_last_transaction > UINT16_MAX || value.reject_last_message > UINT16_MAX ||
        value.sv_total > 255 || value.sv_search > value.sv_total ||
        value.sv_track > value.sv_total - value.sv_search ||
        (value.endpoint_known && !value.port) ||
        value.session != (uint8_t)value.generation) return EINVAL;
    *out = value;
    return 0;
}
struct tlv { const uint8_t *p; uint16_t length; };
static int tlvs(const uint8_t *p, size_t n, struct tlv fields[256]) {
    memset(fields, 0, 256 * sizeof(*fields));
    while (n) {
        if (n < 3) return EINVAL;
        unsigned tag = p[0]; size_t length = r16(p + 1);
        if (length > n - 3 || fields[tag].p) return EINVAL;
        fields[tag].p = p + 3; fields[tag].length = (uint16_t)length;
        p += length + 3; n -= length + 3;
    }
    return 0;
}
int ln_decode_position(const void *packet, size_t length, uint8_t expected_session,
    struct ln_position *out) {
    const uint8_t *p = packet;
    struct tlv fields[256];
    struct ln_position value = {0};
    static const unsigned tags[] = {1, 2, 0x10, 0x11, 0x12, 0x23, 0x25};
    static const unsigned widths[] = {4, 1, 8, 8, 4, 4, 8};
    if (!out) return EINVAL;
    memset(out, 0, sizeof(*out));
    if (!p || length < 7 || length > LN_MAX_PACKET || p[0] != 4 || r16(p + 3) != 0x24 ||
        r16(p + 5) != length - 7 || tlvs(p + 7, length - 7, fields)) return EINVAL;
    for (size_t i = 0; i < sizeof(tags) / sizeof(tags[0]); i++)
        if (fields[tags[i]].p && fields[tags[i]].length != widths[i]) return EINVAL;
    if (!fields[1].p || !fields[2].p || fields[2].p[0] != expected_session) return EINVAL;
    value.session_status = r32(fields[1].p);
    if (value.session_status == 0) {
        if (!fields[0x10].p || !fields[0x11].p) return EINVAL;
        uint64_t lat = r64(fields[0x10].p), lon = r64(fields[0x11].p);
        memcpy(&value.latitude, &lat, sizeof(lat));
        memcpy(&value.longitude, &lon, sizeof(lon));
        if (!(value.latitude >= -90 && value.latitude <= 90 &&
              value.longitude >= -180 && value.longitude <= 180)) return EINVAL;
        if (fields[0x12].p) {
            uint32_t bits = r32(fields[0x12].p), magnitude = bits & UINT32_C(0x7fffffff);
            if (magnitude >= UINT32_C(0x7f800000) || ((bits >> 31) && magnitude)) return EINVAL;
            memcpy(&value.horizontal_uncertainty_m, &bits, sizeof(bits));
            value.has_uncertainty = true;
        }
        if (fields[0x25].p) { value.has_utc = true; value.utc_ms = r64(fields[0x25].p); }
        value.satellite_used = fields[0x23].p && (r32(fields[0x23].p) & 1u);
        value.valid = true;
    }
    *out = value;
    return 0;
}
int ln_parse_snapshot(const void *data, size_t length, struct ln_snapshot *out) {
    const uint8_t *p = data;
    struct ln_snapshot value = {0};
    if (!out) return EINVAL;
    memset(out, 0, sizeof(*out));
    if (!p || length < 24 || length > LN_MAX_SNAPSHOT || r32(p) != UINT32_C(0x434f4c53) ||
        r32(p + 4) != 1 || r32(p + 12) > LN_MAX_RECORDS || r32(p + 20) != length) return EINVAL;
    value.generation = r32(p + 8); value.count = r32(p + 12); value.dropped = r32(p + 16);
    size_t offset = 24;
    for (uint32_t i = 0; i < value.count; i++) {
        if (length - offset < 32) return EINVAL;
        const uint8_t *h = p + offset;
        struct ln_record *r = &value.records[i];
        r->sequence = r32(h); r->generation = r32(h + 4); r->node = r32(h + 8);
        r->port = r32(h + 12); r->session = r32(h + 16); r->packet_length = r32(h + 20);
        r->received_ms = r64(h + 24); offset += 32;
        if (!r->sequence || !value.generation || r->generation != value.generation || !r->port ||
            r->session > 255 || r->session != (uint8_t)value.generation || r->packet_length < 7 ||
            r->packet_length > LN_MAX_PACKET || r->packet_length > length - offset) return EINVAL;
        if (i) {
            const struct ln_record *prior = &value.records[i - 1];
            if (r->sequence != next32(prior->sequence) || r->node != prior->node ||
                r->port != prior->port || r->session != prior->session ||
                r->received_ms < prior->received_ms) return EINVAL;
        }
        r->packet = p + offset; offset += r->packet_length;
        r->flag = r->packet[0]; r->transaction = r16(r->packet + 1); r->message = r16(r->packet + 3);
        if (r16(r->packet + 5) != r->packet_length - 7) return EINVAL;
        if (r->flag == 2) {
            struct tlv fields[256];
            if (!r->transaction || (r->message != 0x21 && r->message != 0x22 && r->message != 0x23) ||
                tlvs(r->packet + 7, r->packet_length - 7, fields) ||
                !fields[2].p || fields[2].length != 4) return EINVAL;
            r->result = r16(fields[2].p); r->error = r16(fields[2].p + 2);
            if (r->result > 1 || (!r->result && r->error)) return EINVAL;
        } else if (r->flag == 4) {
            struct ln_position position;
            if (ln_decode_position(r->packet, r->packet_length, (uint8_t)r->session, &position)) return EINVAL;
        } else return EINVAL;
    }
    if (offset != length) return EINVAL;
    *out = value;
    return 0;
}

static int read_status(const struct ln_backend *b, struct ln_status *out) {
    uint8_t raw[LN_MAX_STATUS]; size_t n = 0;
    int e = b->read_status(b->context, raw, sizeof(raw), &n);
    if (e) return err(e);
    return ln_parse_status(raw, n, out);
}
static bool stable_status(const struct ln_status *a, const struct ln_status *b) {
    return a->generation == b->generation && a->pending == b->pending &&
        a->state == b->state && a->outcome == b->outcome && a->session == b->session &&
        a->endpoint_known == b->endpoint_known && a->node == b->node && a->port == b->port &&
        a->start_accepted == b->start_accepted && a->stop_acked == b->stop_acked &&
        a->gnss_fix == b->gnss_fix && a->ready == b->ready && a->configured == b->configured &&
        a->session_status == b->session_status && a->records == b->records && a->dropped == b->dropped &&
        a->malformed == b->malformed && a->ignored == b->ignored &&
        a->send_error == b->send_error && a->qmi_error == b->qmi_error && a->stop_error == b->stop_error;
}
struct observed {
    struct ln_record record;
    uint8_t packet[LN_MAX_PACKET];
};
struct session {
    uint32_t generation, count;
    uint64_t started_ms, last_now;
    struct observed seen[LN_MAX_RECORDS];
    struct ln_position position;
    bool start_ack, stop_ack, final_position, claimed;
};
static int current_time(const struct ln_backend *b, struct session *s, uint64_t *now) {
    *now = b->now_ms(b->context);
    if (*now < s->last_now) return EINVAL;
    s->last_now = *now;
    return 0;
}
static int observe_records(struct session *s, const struct ln_snapshot *snap,
    const struct ln_status *status, uint64_t now) {
    if (snap->dropped || status->dropped) return ENOBUFS;
    for (uint32_t i = 0; i < snap->count; i++) {
        const struct ln_record *r = &snap->records[i];
        if (!status->endpoint_known || r->node != status->node || r->port != status->port ||
            r->session != status->session || r->received_ms < s->started_ms || r->received_ms > now)
            return EINVAL;
        bool found = false;
        for (uint32_t j = 0; j < s->count; j++) {
            const struct ln_record *old = &s->seen[j].record;
            if (old->sequence != r->sequence) continue;
            if (old->packet_length != r->packet_length || old->received_ms != r->received_ms ||
                old->generation != r->generation || old->node != r->node || old->port != r->port ||
                old->session != r->session || memcmp(s->seen[j].packet, r->packet, r->packet_length))
                return EINVAL;
            found = true; break;
        }
        if (found) continue;
        if (s->count == LN_MAX_RECORDS ||
            (s->count && r->sequence != next32(s->seen[s->count - 1].record.sequence))) return ENOBUFS;
        struct observed *saved = &s->seen[s->count++];
        saved->record = *r; memcpy(saved->packet, r->packet, r->packet_length);
        saved->record.packet = saved->packet;
        if (r->flag == 2) {
            if (r->result || r->error) return EIO;
            if (r->message == 0x22) s->start_ack = true;
            if (r->message == 0x23) s->stop_ack = true;
        } else {
            struct ln_position position;
            int e = ln_decode_position(r->packet, r->packet_length, (uint8_t)r->session, &position);
            if (e) return e;
            if (position.session_status == 0) {
                if (s->final_position) return EINVAL;
                s->final_position = true; s->position = position;
            } else if (position.session_status != 1) return EIO;
        }
    }
    return 0;
}
/* The bracket guarantees generation/source/terminal-state consistency at
 * separate reads; it cannot make the integer control ABI transactional. */
static int observe(const struct ln_backend *b, struct session *s, struct ln_status *last) {
    struct ln_status before, after;
    struct ln_snapshot snap;
    uint8_t raw[LN_MAX_SNAPSHOT]; size_t n = 0;
    int e = read_status(b, &before);
    if (e) return e;
    if (before.generation != s->generation) return EBUSY;
    e = b->read_snapshot(b->context, raw, sizeof(raw), &n);
    if (e) return err(e);
    if ((e = ln_parse_snapshot(raw, n, &snap)) != 0) return e;
    if ((e = read_status(b, &after)) != 0) return e;
    if (after.generation != s->generation || snap.generation != s->generation) return EBUSY;
    if (!stable_status(&before, &after) || before.pending || after.pending ||
        snap.count != after.records || snap.dropped != after.dropped) return EAGAIN;
    *last = after;
    uint64_t now;
    if ((e = current_time(b, s, &now)) != 0) return e;
    if ((e = observe_records(s, &snap, &after, now)) != 0) return e;
    return 0;
}
static int cleanup(const struct ln_backend *b, struct session *s, uint32_t initial_generation,
    const struct ln_status *terminal_proof, struct ln_result *out) {
    struct ln_status status;
    int e = read_status(b, &status);
    if (e) return e; /* Ownership is unknown: never send blind STOP. */
    if (terminal_proof && !stable_status(terminal_proof, &status)) return EBUSY;
    if (status.generation != s->generation) {
        if (s->claimed || status.generation != initial_generation || busy(status.state)) return EBUSY;
        if (!status.pending) { out->cleanup_confirmed = true; return 0; }
        if (status.pending != 1) return EBUSY;
    } else if (!status.pending && !busy(status.state)) {
        out->cleanup_confirmed = true; return 0; /* No redundant racy STOP. */
    }
    if ((e = b->control(b->context, 0)) != 0) return err(e);
    uint64_t began;
    if ((e = current_time(b, s, &began)) != 0) return e;
    for (unsigned poll = 0; poll < 72; poll++) {
        uint64_t now;
        if ((e = read_status(b, &status)) != 0 || (e = current_time(b, s, &now)) != 0) return e;
        if (status.generation == s->generation) s->claimed = true;
        else if (s->claimed || status.generation != initial_generation || busy(status.state)) return EBUSY;
        if (!status.pending && !busy(status.state)) { out->cleanup_confirmed = true; return 0; }
        if (now - began >= 3500) break;
        if ((e = b->sleep_ms(b->context, 50)) != 0) return err(e);
    }
    return ETIMEDOUT;
}
static int abort_error(int (*check_abort)(void *), void *context) {
    int e = check_abort ? check_abort(context) : 0;
    return e ? err(e) : 0;
}
int ln_run_session_with_abort(const struct ln_backend *b, unsigned seconds,
    int (*check_abort)(void *), void *abort_context, struct ln_result *out) {
    struct ln_status initial, last = {0};
    struct session s = {0};
    int failure;
    bool completed = false, abort_failure = false;
    if (!out) return EINVAL;
    memset(out, 0, sizeof(*out));
    if (!b || !b->read_status || !b->read_snapshot || !b->control || !b->now_ms || !b->sleep_ms ||
        !seconds || seconds > 300) return EINVAL;
    if (!b->exclusive_owner) return EPERM;
    if ((failure = abort_error(check_abort, abort_context)) != 0) return failure;
    if ((failure = read_status(b, &initial)) != 0) return failure;
    if (initial.pending || busy(initial.state)) return EBUSY;
    if (!initial.configured || !initial.ready) return ENXIO;
    s.generation = next32(initial.generation);
    s.started_ms = s.last_now = b->now_ms(b->context);
    if ((failure = abort_error(check_abort, abort_context)) != 0) return failure;
    out->generation = s.generation;
    if ((failure = b->control(b->context, seconds)) != 0) return err(failure);
    failure = ETIMEDOUT;
    for (unsigned poll = 0; poll < 6100; poll++) {
        uint64_t now;
        int e = abort_error(check_abort, abort_context);
        if (e) { failure = e; abort_failure = true; break; }
        e = current_time(b, &s, &now);
        if (e) { failure = e; break; }
        if (now - s.started_ms >= (uint64_t)seconds * 1000 + 4000) break;
        struct ln_status current;
        if ((e = read_status(b, &current)) != 0) { failure = e; break; }
        if (current.generation == initial.generation) {
            if (s.claimed || busy(current.state) || current.pending > 1) { failure = EBUSY; break; }
            if (now - s.started_ms >= 3000) break;
        } else {
            if (current.generation != s.generation) { failure = EBUSY; break; }
            s.claimed = true;
            e = observe(b, &s, &last);
            if (e && e != EAGAIN) { failure = e; break; }
            if (!e && !last.pending && !busy(last.state)) {
                completed = true;
                failure = (last.state == LN_DONE && last.outcome == LN_GNSS &&
                    last.configured && last.ready && last.session_status == 0 &&
                    last.start_accepted && last.stop_acked && last.gnss_fix &&
                    !last.send_error && !last.qmi_error && !last.stop_error &&
                    s.start_ack && s.stop_ack && s.final_position && s.position.satellite_used) ? 0 : EIO;
                if (!failure && (failure = abort_error(check_abort, abort_context)) != 0)
                    abort_failure = true;
                break;
            }
        }
        if ((e = b->sleep_ms(b->context, 50)) != 0) { failure = err(e); break; }
    }
    out->start_ack = s.start_ack; out->stop_ack = s.stop_ack;
    out->final_position = s.final_position; out->records_seen = s.count; out->dropped = last.dropped;
    /* EBUSY supplied by the abort callback is not evidence of a foreign owner. */
    out->cleanup_error = failure == EBUSY && !abort_failure ? EBUSY :
        cleanup(b, &s, initial.generation, !failure && completed ? &last : NULL, out);
    if (!failure && out->cleanup_error) failure = out->cleanup_error;
    if (!failure && completed && out->cleanup_confirmed) {
        failure = abort_error(check_abort, abort_context);
        if (!failure) { out->verified = true; out->position = s.position; }
    }
    return failure;
}
int ln_run_session(const struct ln_backend *b, unsigned seconds, struct ln_result *out) {
    return ln_run_session_with_abort(b, seconds, NULL, NULL, out);
}
