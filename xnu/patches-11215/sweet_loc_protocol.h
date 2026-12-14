/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef SWEET_LOC_PROTOCOL_H
#define SWEET_LOC_PROTOCOL_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#ifdef KERNEL
#include <libkern/libkern.h>
#else
#include <string.h>
#endif
#define SL_MAX_PACKET 4096u
#define SL_MAX_SV_PACKET (7u + 9476u) /* QMI header plus maximum GNSS SV Info payload. */
#define SL_COMMAND_MS 3000u
#define SL_LOOKUP_MS 5000u
#define SL_RECORDS 8u
#define SL_SNAPSHOT_MAGIC 0x434f4c53u
#define SL_SNAPSHOT_HEADER 24u
#define SL_RECORD_HEADER 32u
#define SL_SNAPSHOT_MAX (SL_SNAPSHOT_HEADER + SL_RECORDS * (SL_RECORD_HEADER + SL_MAX_PACKET))
#define SL_REG_EVENTS_MASK UINT64_C(0x83) /* Position, GNSS SV info and engine state. */
enum sl_state { SL_OFF, SL_LOOKUP, SL_REGISTER_READY, SL_REGISTER_WAIT,
    SL_START_READY, SL_START_WAIT, SL_RUNNING, SL_STOP_READY, SL_STOP_WAIT, SL_DONE, SL_FAILED };
enum sl_outcome { SL_NONE, SL_GNSS, SL_POSITION, SL_STOPPED, SL_TIMEOUT,
    SL_SERVER_GONE, SL_TRANSPORT_DOWN, SL_QMI_ERROR, SL_SEND_ERROR, SL_POSITION_ERROR };
enum sl_reject_reason { SL_REJECT_NONE, SL_REJECT_SOURCE, SL_REJECT_DEADLINE,
    SL_REJECT_MALFORMED, SL_REJECT_OTHER };
enum sl_bad_reason { SL_BAD_NONE, SL_BAD_FRAME, SL_BAD_RESPONSE_TLVS, SL_BAD_RESPONSE_RESULT,
    SL_BAD_POSITION_TLVS, SL_BAD_POSITION_FIELDS, SL_BAD_POSITION_SESSION, SL_BAD_POSITION_COORDINATES,
    SL_BAD_POSITION_ACCURACY, SL_BAD_SV_TLVS, SL_BAD_SV_ALTITUDE, SL_BAD_SV_LEGACY_SIZE,
    SL_BAD_SV_EXPANDED_SIZE, SL_BAD_ENGINE_TLVS, SL_BAD_ENGINE_STATE, SL_BAD_REASONS };
enum sl_bad_type { SL_BAD_OTHER, SL_BAD_RESPONSE, SL_BAD_POSITION, SL_BAD_SV, SL_BAD_ENGINE, SL_BAD_TYPES };
struct sl_client {
    enum sl_state state; enum sl_outcome outcome;
    uint32_t generation, node, port, malformed, ignored, send_error;
    uint32_t session_status, stop_error;
    uint32_t engine_indications, engine_state, sv_indications, sv_total, sv_search, sv_track;
    uint32_t intermediate_indications;
    uint32_t reject_source, reject_deadline, reject_malformed, reject_other;
    uint32_t reject_last_length, reject_last_node, reject_last_port;
    uint32_t bad_by_type[SL_BAD_TYPES], bad_by_reason[SL_BAD_REASONS];
    uint32_t bad_last_length, sv_expanded_indications, sv_unknown_status;
    uint32_t sv_legacy_indications, sv_missing, sv_empty, sv_peak, sv_search_peak, sv_track_peak;
    enum sl_bad_reason bad_last_reason;
    uint16_t bad_last_transaction, bad_last_message;
    uint8_t bad_last_flag;
    uint16_t next_txn, txn, message, qmi_error;
    uint16_t reject_last_transaction, reject_last_message;
    uint8_t session, reject_last_reason, reject_last_flag;
    bool endpoint, start_sent, start_accepted, stop_acked, report_final, satellite, last_rx_diagnostic;
    enum sl_outcome report_outcome;
    uint64_t deadline_ms, phase_ms;
};
struct sl_action { uint32_t node, port; uint16_t txn, message; size_t length; uint8_t bytes[32]; };
static inline uint16_t sl_r16(const uint8_t *p) { return (uint16_t)(p[0] | (uint16_t)p[1] << 8); }
static inline uint32_t sl_r32(const uint8_t *p) {
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}
static inline uint64_t sl_r64(const uint8_t *p) { return (uint64_t)sl_r32(p) | (uint64_t)sl_r32(p + 4) << 32; }
static inline void sl_inc(uint32_t *value) { if (*value != UINT32_MAX) ++*value; }
/* Keep only transport metadata for rejected packets; never retain their payload. */
static inline void sl_reject(struct sl_client *c, uint8_t reason, uint32_t node, uint32_t port,
    const uint8_t *p, size_t length) {
    if (reason == SL_REJECT_SOURCE) sl_inc(&c->reject_source);
    else if (reason == SL_REJECT_DEADLINE) sl_inc(&c->reject_deadline);
    else if (reason == SL_REJECT_MALFORMED) sl_inc(&c->reject_malformed);
    else sl_inc(&c->reject_other);
    c->reject_last_reason = reason; c->reject_last_node = node; c->reject_last_port = port;
    c->reject_last_length = length > UINT32_MAX ? UINT32_MAX : (uint32_t)length;
    c->reject_last_flag = p && length ? p[0] : 0;
    c->reject_last_transaction = p && length >= 3 ? sl_r16(p + 1) : 0;
    c->reject_last_message = p && length >= 5 ? sl_r16(p + 3) : 0;
}
/* Malformed packets are from the current endpoint. Keep their last header
 * separately so a late but well-formed packet cannot erase the evidence. */
static inline bool sl_bad_packet(struct sl_client *c, enum sl_bad_reason reason,
    uint32_t node, uint32_t port, const uint8_t *p, size_t length) {
    sl_inc(&c->malformed);
    sl_reject(c, SL_REJECT_MALFORMED, node, port, p, length);
    c->bad_last_reason = reason;
    c->bad_last_length = c->reject_last_length;
    c->bad_last_flag = c->reject_last_flag;
    c->bad_last_transaction = c->reject_last_transaction;
    c->bad_last_message = c->reject_last_message;
    enum sl_bad_type type = SL_BAD_OTHER;
    if (c->bad_last_flag == 2 && c->bad_last_message >= 0x21 && c->bad_last_message <= 0x23)
        type = SL_BAD_RESPONSE;
    else if (c->bad_last_flag == 4) {
        if (c->bad_last_message == 0x24) type = SL_BAD_POSITION;
        if (c->bad_last_message == 0x25) type = SL_BAD_SV;
        if (c->bad_last_message == 0x2b) type = SL_BAD_ENGINE;
    }
    sl_inc(&c->bad_by_type[type]);
    sl_inc(&c->bad_by_reason[reason]);
    return false;
}
static inline void sl_w16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static inline void sl_w32(uint8_t *p, uint32_t v) { for (unsigned i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (8 * i)); }
static inline void sl_w64(uint8_t *p, uint64_t v) { sl_w32(p, (uint32_t)v); sl_w32(p + 4, (uint32_t)(v >> 32)); }
static inline bool sl_busy(const struct sl_client *c) { return c->state >= SL_LOOKUP && c->state <= SL_STOP_WAIT; }
static inline bool sl_good(enum sl_outcome o) { return o == SL_GNSS || o == SL_POSITION || o == SL_STOPPED; }
static inline void sl_begin(struct sl_client *c, uint64_t now, uint32_t seconds) {
    uint32_t generation = c->generation + 1; uint16_t next = c->next_txn;
    memset(c, 0, sizeof(*c)); c->generation = generation ? generation : 1;
    c->next_txn = next; c->session = (uint8_t)c->generation;
    c->state = SL_LOOKUP; c->deadline_ms = now + (uint64_t)seconds * 1000; c->phase_ms = now + SL_LOOKUP_MS;
}
static inline void sl_end(struct sl_client *c, enum sl_outcome why, uint64_t now) {
    c->outcome = why;
    if (c->start_sent && c->endpoint) { c->state = SL_STOP_READY; c->phase_ms = now + SL_COMMAND_MS; }
    else c->state = sl_good(why) ? SL_DONE : SL_FAILED;
}
static inline void sl_stop(struct sl_client *c, uint64_t now) {
    if (sl_busy(c) && c->state != SL_STOP_READY && c->state != SL_STOP_WAIT) sl_end(c, SL_STOPPED, now);
}
static inline void sl_down(struct sl_client *c) {
    if (c->state != SL_OFF) { c->outcome = SL_TRANSPORT_DOWN; c->state = SL_FAILED; }
    c->endpoint = false; c->start_accepted = false; c->stop_acked = false;
    c->report_final = false; c->satellite = false; c->report_outcome = SL_NONE;
}
static inline void sl_server(struct sl_client *c, bool arrived, uint32_t service,
    uint32_t version, uint32_t instance, uint32_t node, uint32_t port, uint64_t now) {
    if (service != 16 || version != 2 || instance != 0 || !port) return;
    if (arrived && c->state == SL_LOOKUP) {
        /* Discovery callbacks run before the owner's next timeout poll. */
        if (now >= c->deadline_ms || now >= c->phase_ms) { sl_end(c, SL_TIMEOUT, now); return; }
        c->endpoint = true; c->node = node; c->port = port;
        c->state = SL_REGISTER_READY; c->phase_ms = now + SL_COMMAND_MS;
    } else if (!arrived && sl_busy(c) && c->endpoint && node == c->node && port == c->port) {
        c->endpoint = false; c->outcome = SL_SERVER_GONE; c->state = SL_FAILED;
    }
}
static inline bool sl_tlvs(const uint8_t *p, size_t n) {
    uint8_t seen[32] = { 0 };
    while (n) {
        if (n < 3) return false;
        size_t len = sl_r16(p + 1); unsigned tag = p[0];
        if (len > n - 3 || (seen[tag >> 3] & (1u << (tag & 7)))) return false;
        seen[tag >> 3] |= (uint8_t)(1u << (tag & 7)); p += len + 3; n -= len + 3;
    }
    return true;
}
static inline const uint8_t *sl_field(const uint8_t *p, size_t n, unsigned tag, size_t *size) {
    while (n >= 3) {
        size_t len = sl_r16(p + 1); if (len > n - 3) break;
        if (p[0] == tag) { *size = len; return p + 3; } p += len + 3; n -= len + 3;
    }
    *size = 0; return NULL;
}
/* IEEE-754 finite range checks without floating-point instructions in the kernel. */
static inline bool sl_coordinate(const uint8_t *p, uint64_t limit) {
    return (sl_r64(p) & UINT64_C(0x7fffffffffffffff)) <= limit;
}
static inline enum sl_bad_reason sl_position(struct sl_client *c, const uint8_t *p, size_t n) {
    static const uint8_t tags[] = { 1, 2, 0x10, 0x11, 0x12, 0x23, 0x25 };
    static const uint8_t widths[] = { 4, 1, 8, 8, 4, 4, 8 };
    size_t size; const uint8_t *v;
    for (unsigned i = 0; i < sizeof(tags); i++) {
        v = sl_field(p, n, tags[i], &size); if (v && size != widths[i]) return SL_BAD_POSITION_FIELDS;
    }
    v = sl_field(p, n, 1, &size); if (!v) return SL_BAD_POSITION_FIELDS;
    uint32_t status = sl_r32(v);
    v = sl_field(p, n, 2, &size); if (!v) return SL_BAD_POSITION_FIELDS;
    if (v[0] != c->session) return SL_BAD_POSITION_SESSION;
    if (status == 0) {
        v = sl_field(p, n, 0x10, &size);
        if (!v || !sl_coordinate(v, UINT64_C(0x4056800000000000))) return SL_BAD_POSITION_COORDINATES;
        v = sl_field(p, n, 0x11, &size);
        if (!v || !sl_coordinate(v, UINT64_C(0x4066800000000000))) return SL_BAD_POSITION_COORDINATES;
        v = sl_field(p, n, 0x12, &size);
        if (v) {
            uint32_t bits = sl_r32(v), magnitude = bits & 0x7fffffffu;
            if (magnitude >= 0x7f800000u || ((bits & 0x80000000u) && magnitude)) return SL_BAD_POSITION_ACCURACY;
        }
    }
    c->session_status = status;
    if (status != 1) {
        c->report_final = true; v = sl_field(p, n, 0x23, &size);
        c->satellite = status == 0 && v && (sl_r32(v) & 1u);
        c->report_outcome = status != 0 ? SL_POSITION_ERROR : c->satellite ? SL_GNSS : SL_POSITION;
    }
    return SL_BAD_NONE;
}
struct sl_sv_counts { uint32_t total, search, track, unknown; };
/* Qualcomm's LOC v02 IDL uses 1=idle, 2=search, 3=track. The optional
 * expanded list wraps each 28-byte entry and adds one frequency byte. */
static inline bool sl_sv_list(const uint8_t *v, size_t size, size_t stride, struct sl_sv_counts *s) {
    if (size < 1 || size != 1u + (size_t)v[0] * stride) return false;
    *s = (struct sl_sv_counts){ .total = v[0] };
    v++;
    for (uint32_t i = 0; i < s->total; i++, v += stride) {
        if (!(sl_r32(v) & 8u)) continue;
        switch (sl_r32(v + 11)) {
        case 1: break;
        case 2: s->search++; break;
        case 3: s->track++; break;
        default: s->unknown++; break;
        }
    }
    return true;
}
static inline enum sl_bad_reason sl_sv_info(struct sl_client *c, const uint8_t *p, size_t n) {
    size_t size; const uint8_t *v = sl_field(p, n, 1, &size);
    if (!v || size != 1 || v[0] > 1) return SL_BAD_SV_ALTITUDE;
    struct sl_sv_counts s = {0};
    v = sl_field(p, n, 0x10, &size);
    const bool legacy = v != NULL;
    if (v && !sl_sv_list(v, size, 28, &s)) return SL_BAD_SV_LEGACY_SIZE;
    v = sl_field(p, n, 0x11, &size);
    if (v && !sl_sv_list(v, size, 29, &s)) return SL_BAD_SV_EXPANDED_SIZE;
    /* The two lists can describe the same observations. Use the expanded
     * view if supplied, and retain counts only, never IDs or signal data. */
    if (legacy) sl_inc(&c->sv_legacy_indications);
    if (v) sl_inc(&c->sv_expanded_indications);
    if (!legacy && !v) sl_inc(&c->sv_missing);
    else if (!s.total) sl_inc(&c->sv_empty);
    if (s.total > c->sv_peak) c->sv_peak = s.total;
    if (s.search > c->sv_search_peak) c->sv_search_peak = s.search;
    if (s.track > c->sv_track_peak) c->sv_track_peak = s.track;
    sl_inc(&c->sv_indications);
    c->sv_total = s.total; c->sv_search = s.search; c->sv_track = s.track;
    uint32_t room = UINT32_MAX - c->sv_unknown_status;
    c->sv_unknown_status += s.unknown < room ? s.unknown : room;
    return SL_BAD_NONE;
}
static inline bool sl_receive(struct sl_client *c, uint32_t node, uint32_t port,
    const void *data, size_t length, uint64_t now) {
    const uint8_t *p = data;
    c->last_rx_diagnostic = false;
    if (!sl_busy(c) || !c->endpoint || node != c->node || port != c->port) {
        sl_reject(c, SL_REJECT_SOURCE, node, port, p, length); c->ignored++; return false;
    }
    if (c->state == SL_STOP_READY || c->state == SL_STOP_WAIT) {
        if (now >= c->phase_ms) {
            c->stop_error = SL_TIMEOUT; c->state = SL_FAILED;
            sl_reject(c, SL_REJECT_DEADLINE, node, port, p, length); return false;
        }
    } else if (now >= c->deadline_ms || (c->state != SL_RUNNING && now >= c->phase_ms)) {
        sl_end(c, SL_TIMEOUT, now); sl_reject(c, SL_REJECT_DEADLINE, node, port, p, length); c->ignored++; return false;
    }
    if (!p || length < 7)
        return sl_bad_packet(c, SL_BAD_FRAME, node, port, p, length);
    uint16_t txn = sl_r16(p + 1), msg = sl_r16(p + 3);
    const bool sv = p[0] == 4 && msg == 0x25;
    /* SV data never enters the snapshot, which retains its smaller v1 bound. */
    if (length > (sv ? SL_MAX_SV_PACKET : SL_MAX_PACKET) || sl_r16(p + 5) != length - 7)
        return sl_bad_packet(c, SL_BAD_FRAME, node, port, p, length);
    if (p[0] == 2) {
        if ((c->state != SL_REGISTER_WAIT && c->state != SL_START_WAIT && c->state != SL_STOP_WAIT) ||
            txn != c->txn || msg != c->message) {
            sl_reject(c, SL_REJECT_OTHER, node, port, p, length); c->ignored++; return false;
        }
        size_t size; const uint8_t *result;
        if (!sl_tlvs(p + 7, length - 7))
            return sl_bad_packet(c, SL_BAD_RESPONSE_TLVS, node, port, p, length);
        result = sl_field(p + 7, length - 7, 2, &size);
        if (!result || size != 4 || sl_r16(result) > 1 || (!sl_r16(result) && sl_r16(result + 2)))
            return sl_bad_packet(c, SL_BAD_RESPONSE_RESULT, node, port, p, length);
        uint16_t error = sl_r16(result + 2);
        if (sl_r16(result)) {
            if (c->state == SL_STOP_WAIT) { c->stop_error = error ? error : 1; c->state = SL_FAILED; }
            else { c->qmi_error = error ? error : 1; sl_end(c, SL_QMI_ERROR, now); }
        } else if (c->state == SL_REGISTER_WAIT) { c->state = SL_START_READY; c->phase_ms = now + SL_COMMAND_MS; }
        else if (c->state == SL_START_WAIT) {
            c->start_accepted = true; c->state = SL_RUNNING;
            if (c->report_final) sl_end(c, c->report_outcome, now);
        } else { c->stop_acked = true; c->state = sl_good(c->outcome) ? SL_DONE : SL_FAILED; }
        return true;
    }
    if ((sv || (p[0] == 4 && msg == 0x2b)) &&
        c->state >= SL_REGISTER_WAIT && c->state <= SL_RUNNING) {
        if (!sl_tlvs(p + 7, length - 7))
            return sl_bad_packet(c, sv ? SL_BAD_SV_TLVS : SL_BAD_ENGINE_TLVS, node, port, p, length);
        size_t size; const uint8_t *v;
        if (msg == 0x2b) {
            v = sl_field(p + 7, length - 7, 1, &size);
            if (!v || size != 4 || (sl_r32(v) != 1 && sl_r32(v) != 2))
                return sl_bad_packet(c, SL_BAD_ENGINE_STATE, node, port, p, length);
            c->engine_state = sl_r32(v); sl_inc(&c->engine_indications);
        } else {
            enum sl_bad_reason reason = sl_sv_info(c, p + 7, length - 7);
            if (reason != SL_BAD_NONE) return sl_bad_packet(c, reason, node, port, p, length);
        }
        c->last_rx_diagnostic = true; return true;
    }
    if (p[0] != 4 || msg != 0x24 || !c->start_sent ||
        (c->state != SL_START_WAIT && c->state != SL_RUNNING)) {
        sl_reject(c, SL_REJECT_OTHER, node, port, p, length); c->ignored++; return false;
    }
    if (c->report_final) { sl_reject(c, SL_REJECT_OTHER, node, port, p, length); c->ignored++; return false; }
    if (!sl_tlvs(p + 7, length - 7))
        return sl_bad_packet(c, SL_BAD_POSITION_TLVS, node, port, p, length);
    enum sl_bad_reason reason = sl_position(c, p + 7, length - 7);
    if (reason != SL_BAD_NONE) return sl_bad_packet(c, reason, node, port, p, length);
    /* Intermediate reports cannot prove a fix. Count them outside the evidence
     * ring so a long satellite search cannot overwrite the Start response. */
    if (c->session_status == 1) {
        sl_inc(&c->intermediate_indications); c->last_rx_diagnostic = true;
    }
    if (c->state == SL_RUNNING && c->report_final) sl_end(c, c->report_outcome, now);
    return true;
}
static inline bool sl_prepare(struct sl_client *c, uint64_t now, struct sl_action *a) {
    if (!sl_busy(c)) return false;
    if (c->state == SL_STOP_READY || c->state == SL_STOP_WAIT) {
        if (now >= c->phase_ms) { c->stop_error = SL_TIMEOUT; c->state = SL_FAILED; return false; }
    } else if (now >= c->deadline_ms ||
        (c->state != SL_RUNNING && now >= c->phase_ms)) sl_end(c, SL_TIMEOUT, now);
    memset(a, 0, sizeof(*a)); a->node = c->node; a->port = c->port;
    a->txn = (uint16_t)(c->next_txn + 1); if (!a->txn) a->txn = 1;
    uint8_t *p = a->bytes + 7;
    if (c->state == SL_REGISTER_READY) {
        a->message = 0x21; p[0] = 1; sl_w16(p + 1, 8); sl_w64(p + 3, SL_REG_EVENTS_MASK); a->length = 18;
    } else if (c->state == SL_START_READY) {
        a->message = 0x22;
        p[0] = 1; sl_w16(p + 1, 1); p[3] = c->session;
        p[4] = 0x10; sl_w16(p + 5, 4); sl_w32(p + 7, 2);
        p[11] = 0x12; sl_w16(p + 12, 4); sl_w32(p + 14, 1); a->length = 25;
    } else if (c->state == SL_STOP_READY) {
        a->message = 0x23; p[0] = 1; sl_w16(p + 1, 1); p[3] = c->session; a->length = 11;
    } else return false;
    a->bytes[0] = 0; sl_w16(a->bytes + 1, a->txn); sl_w16(a->bytes + 3, a->message);
    sl_w16(a->bytes + 5, (uint16_t)(a->length - 7)); return true;
}
static inline void sl_sent(struct sl_client *c, const struct sl_action *a, uint64_t now) {
    c->next_txn = c->txn = a->txn; c->message = a->message;
    /* STOP READY and WAIT share one 3s deadline, including backpressure retries. */
    if (a->message != 0x23) c->phase_ms = now + SL_COMMAND_MS;
    if (a->message == 0x21) c->state = SL_REGISTER_WAIT;
    else if (a->message == 0x22) { c->start_sent = true; c->state = SL_START_WAIT; }
    else c->state = SL_STOP_WAIT;
}
static inline void sl_send_failed(struct sl_client *c, uint32_t error, uint64_t now) {
    c->send_error = error;
    if (c->state == SL_STOP_READY) { c->stop_error = error; c->state = SL_FAILED; }
    else sl_end(c, SL_SEND_ERROR, now);
}
#endif
