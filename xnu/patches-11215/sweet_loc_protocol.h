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
struct sl_client {
    enum sl_state state; enum sl_outcome outcome;
    uint32_t generation, node, port, malformed, ignored, send_error;
    uint32_t session_status, stop_error;
    uint32_t engine_indications, engine_state, sv_indications, sv_total, sv_search, sv_track;
    uint32_t intermediate_indications;
    uint32_t reject_source, reject_deadline, reject_malformed, reject_other;
    uint32_t reject_last_length, reject_last_node, reject_last_port;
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
    if (reason == 1) sl_inc(&c->reject_source);
    else if (reason == 2) sl_inc(&c->reject_deadline);
    else if (reason == 3) sl_inc(&c->reject_malformed);
    else sl_inc(&c->reject_other);
    c->reject_last_reason = reason; c->reject_last_node = node; c->reject_last_port = port;
    c->reject_last_length = length > UINT32_MAX ? UINT32_MAX : (uint32_t)length;
    c->reject_last_flag = p && length ? p[0] : 0;
    c->reject_last_transaction = p && length >= 3 ? sl_r16(p + 1) : 0;
    c->reject_last_message = p && length >= 5 ? sl_r16(p + 3) : 0;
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
static inline bool sl_position(struct sl_client *c, const uint8_t *p, size_t n) {
    static const uint8_t tags[] = { 1, 2, 0x10, 0x11, 0x12, 0x23, 0x25 };
    static const uint8_t widths[] = { 4, 1, 8, 8, 4, 4, 8 };
    size_t size; const uint8_t *v;
    for (unsigned i = 0; i < sizeof(tags); i++) {
        v = sl_field(p, n, tags[i], &size); if (v && size != widths[i]) return false;
    }
    v = sl_field(p, n, 1, &size); if (!v || size != 4) return false;
    uint32_t status = sl_r32(v);
    v = sl_field(p, n, 2, &size); if (!v || size != 1 || v[0] != c->session) return false;
    if (status == 0) {
        v = sl_field(p, n, 0x10, &size);
        if (!v || !sl_coordinate(v, UINT64_C(0x4056800000000000))) return false;
        v = sl_field(p, n, 0x11, &size);
        if (!v || !sl_coordinate(v, UINT64_C(0x4066800000000000))) return false;
        v = sl_field(p, n, 0x12, &size);
        if (v) {
            uint32_t bits = sl_r32(v), magnitude = bits & 0x7fffffffu;
            if (magnitude >= 0x7f800000u || ((bits & 0x80000000u) && magnitude)) return false;
        }
    }
    c->session_status = status;
    if (status != 1) {
        c->report_final = true; v = sl_field(p, n, 0x23, &size);
        c->satellite = status == 0 && v && (sl_r32(v) & 1u);
        c->report_outcome = status != 0 ? SL_POSITION_ERROR : c->satellite ? SL_GNSS : SL_POSITION;
    }
    return true;
}
/* GNSS SV Info uses a bounded array of 28-byte IDL records. Retain counts
 * only; the satellite list, signal values, and raw indication are discarded. */
static inline bool sl_sv_info(const uint8_t *p, size_t n, uint32_t *total,
    uint32_t *search, uint32_t *track) {
    size_t size; const uint8_t *v = sl_field(p, n, 1, &size);
    if (!v || size != 1 || v[0] > 1) return false;
    v = sl_field(p, n, 0x10, &size);
    *total = *search = *track = 0;
    if (!v) return true;
    if (size < 1) return false;
    uint32_t count = v[0];
    if (size != 1u + (size_t)count * 28u) return false;
    *total = count; v++;
    for (uint32_t i = 0; i < count; i++, v += 28) {
        uint32_t valid = sl_r32(v), state = sl_r32(v + 11);
        if (valid & 8u) {
            if (state > 2) return false;
            if (state == 1) sl_inc(search);
            if (state == 2) sl_inc(track);
        }
    }
    return true;
}
static inline bool sl_receive(struct sl_client *c, uint32_t node, uint32_t port,
    const void *data, size_t length, uint64_t now) {
    const uint8_t *p = data;
    c->last_rx_diagnostic = false;
    if (!sl_busy(c) || !c->endpoint || node != c->node || port != c->port) {
        sl_reject(c, 1, node, port, p, length); c->ignored++; return false;
    }
    if (c->state == SL_STOP_READY || c->state == SL_STOP_WAIT) {
        if (now >= c->phase_ms) {
            c->stop_error = SL_TIMEOUT; c->state = SL_FAILED;
            sl_reject(c, 2, node, port, p, length); return false;
        }
    } else if (now >= c->deadline_ms || (c->state != SL_RUNNING && now >= c->phase_ms)) {
        sl_end(c, SL_TIMEOUT, now); sl_reject(c, 2, node, port, p, length); c->ignored++; return false;
    }
    if (!p || length < 7 || length > SL_MAX_PACKET || sl_r16(p + 5) != length - 7) {
        c->malformed++; sl_reject(c, 3, node, port, p, length); return false;
    }
    uint16_t txn = sl_r16(p + 1), msg = sl_r16(p + 3);
    if (p[0] == 2) {
        if ((c->state != SL_REGISTER_WAIT && c->state != SL_START_WAIT && c->state != SL_STOP_WAIT) ||
            txn != c->txn || msg != c->message) {
            sl_reject(c, 4, node, port, p, length); c->ignored++; return false;
        }
        size_t size; const uint8_t *result;
        if (!sl_tlvs(p + 7, length - 7) || !(result = sl_field(p + 7, length - 7, 2, &size)) || size != 4 ||
            sl_r16(result) > 1 || (!sl_r16(result) && sl_r16(result + 2))) {
            c->malformed++; sl_reject(c, 3, node, port, p, length); return false;
        }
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
    if (p[0] == 4 && (msg == 0x25 || msg == 0x2b) &&
        c->state >= SL_REGISTER_WAIT && c->state <= SL_RUNNING) {
        if (!sl_tlvs(p + 7, length - 7)) {
            c->malformed++; sl_reject(c, 3, node, port, p, length); return false;
        }
        size_t size; const uint8_t *v;
        if (msg == 0x2b) {
            v = sl_field(p + 7, length - 7, 1, &size);
            if (!v || size != 4 || (sl_r32(v) != 1 && sl_r32(v) != 2)) {
                c->malformed++; sl_reject(c, 3, node, port, p, length); return false;
            }
            c->engine_state = sl_r32(v); sl_inc(&c->engine_indications);
        } else {
            uint32_t total, search, track;
            if (!sl_sv_info(p + 7, length - 7, &total, &search, &track)) {
                c->malformed++; sl_reject(c, 3, node, port, p, length); return false;
            }
            c->sv_total = total; c->sv_search = search; c->sv_track = track;
            sl_inc(&c->sv_indications);
        }
        c->last_rx_diagnostic = true; return true;
    }
    if (p[0] != 4 || msg != 0x24 || !c->start_sent ||
        (c->state != SL_START_WAIT && c->state != SL_RUNNING)) {
        sl_reject(c, 4, node, port, p, length); c->ignored++; return false;
    }
    if (c->report_final) { sl_reject(c, 4, node, port, p, length); c->ignored++; return false; }
    if (!sl_tlvs(p + 7, length - 7) || !sl_position(c, p + 7, length - 7)) {
        c->malformed++; sl_reject(c, 3, node, port, p, length); return false;
    }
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
