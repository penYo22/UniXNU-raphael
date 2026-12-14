/* SPDX-License-Identifier: BSD-2-Clause */
/* On-demand LOC v2 client. No iOS provider, coordinate injection or boot session.
 * QRTR operations run on the owner thread; sysctls only queue control.
 * Requires nonblocking try_send/close_nowait transport methods. */
#include <kern/clock.h>
#include <kern/kalloc.h>
#include <kern/locks.h>
#include <libkern/libkern.h>
#include <sys/errno.h>
#include <sys/kauth.h>
#include <sys/sysctl.h>
#include <sys/systm.h>
#include <sys/hakios.loc.h>
#include <sys/hakios.qrtr.h>
#include <sys/sweet_loc_protocol.h>
static LCK_GRP_DECLARE(loc_lock_group, "sweet-loc");
static LCK_MTX_DECLARE(loc_lock, &loc_lock_group);
static const struct hakios_qrtr_ops *loc_transport;
static struct hakios_qrtr_port *loc_port;
static struct sl_client loc_client;
static bool loc_work, loc_owner_ready;
static unsigned loc_command;
static uint32_t loc_seconds, loc_sequence, loc_count, loc_head, loc_dropped;
static struct loc_record {
    uint32_t sequence, generation, node, port, session, length;
    uint64_t received_ms;
    uint8_t bytes[SL_MAX_PACKET];
} loc_records[SL_RECORDS];
static uint64_t loc_now_ms(void) {
    uint64_t ns; absolutetime_to_nanoseconds(mach_absolute_time(), &ns); return ns / 1000000;
}
static void loc_clear_records(void) {
    bzero(loc_records, sizeof(loc_records)); loc_count = loc_head = loc_dropped = 0;
}
static void loc_receive(__unused void *context, uint32_t node, uint32_t port, const void *data, size_t length) {
    uint64_t now = loc_now_ms();
    lck_mtx_lock(&loc_lock);
    if (sl_receive(&loc_client, node, port, data, length, now) &&
        !loc_client.last_rx_diagnostic && length <= SL_MAX_PACKET) {
        struct loc_record *r = &loc_records[loc_head];
        if (++loc_sequence == 0) ++loc_sequence;
        r->sequence = loc_sequence; r->generation = loc_client.generation;
        r->node = node; r->port = port; r->session = loc_client.session;
        r->length = (uint32_t)length; r->received_ms = now;
        memcpy(r->bytes, data, length); loc_head = (loc_head + 1) % SL_RECORDS;
        if (loc_count < SL_RECORDS) loc_count++; else loc_dropped++;
    }
    lck_mtx_unlock(&loc_lock);
}
static void loc_server(__unused void *context, bool arrived, uint32_t service, uint32_t version,
    uint32_t instance, uint32_t node, uint32_t port) {
    lck_mtx_lock(&loc_lock);
    sl_server(&loc_client, arrived, service, version, instance, node, port, loc_now_ms());
    lck_mtx_unlock(&loc_lock);
}
void hakios_loc_configure(const struct hakios_qrtr_ops *transport) {
    lck_mtx_lock(&loc_lock);
    if (loc_transport == NULL && transport != NULL && transport->open != NULL &&
        transport->lookup != NULL && transport->try_send != NULL && transport->close_nowait != NULL)
        loc_transport = transport;
    lck_mtx_unlock(&loc_lock);
}
void hakios_loc_poll(void) {
    const struct hakios_qrtr_ops *transport = loc_transport;
    struct hakios_qrtr_port *closing = NULL; struct sl_action action; uint64_t now; int error;
    if (transport == NULL) return;
    if (!__atomic_load_n(&loc_owner_ready, __ATOMIC_RELAXED))
        __atomic_store_n(&loc_owner_ready, true, __ATOMIC_RELEASE);
    if (!__atomic_load_n(&loc_work, __ATOMIC_ACQUIRE)) return;
    now = loc_now_ms(); lck_mtx_lock(&loc_lock);
    if (loc_command == 1) {
        sl_begin(&loc_client, now, loc_seconds); loc_clear_records(); loc_command = 0;
    } else if (loc_command == 2) { sl_stop(&loc_client, now); loc_command = 0; }
    if (sl_busy(&loc_client) && loc_port == NULL) {
        loc_port = transport->open(loc_receive, loc_server, NULL);
        if (loc_port == NULL) sl_send_failed(&loc_client, ENOSPC, now);
        else {
            error = transport->lookup(loc_port, 16, 2, 0);
            if (error != 0) sl_send_failed(&loc_client, (uint32_t)(error < 0 ? -error : error), now);
        }
    }
    if (loc_port != NULL && sl_prepare(&loc_client, now, &action)) {
        error = transport->try_send(loc_port, action.node, action.port, action.bytes, action.length);
        if (error == 0) sl_sent(&loc_client, &action, now);
        else if (error != EAGAIN && error != ENOBUFS && error != ENOMEM)
            sl_send_failed(&loc_client, (uint32_t)(error < 0 ? -error : error), now);
    }
    if (!sl_busy(&loc_client)) {
        closing = loc_port; loc_port = NULL; loc_seconds = 0;
        __atomic_store_n(&loc_work, false, __ATOMIC_RELEASE);
    }
    lck_mtx_unlock(&loc_lock);
    if (closing != NULL) transport->close_nowait(closing);
}
void hakios_loc_transport_down(void) {
    struct hakios_qrtr_port *closing; const struct hakios_qrtr_ops *transport = loc_transport;
    lck_mtx_lock(&loc_lock); __atomic_store_n(&loc_owner_ready, false, __ATOMIC_RELEASE);
    if (loc_command == 1) sl_begin(&loc_client, loc_now_ms(), loc_seconds);
    sl_down(&loc_client); loc_clear_records(); closing = loc_port; loc_port = NULL; loc_command = 0; loc_seconds = 0;
    __atomic_store_n(&loc_work, false, __ATOMIC_RELEASE); lck_mtx_unlock(&loc_lock);
    if (closing != NULL && transport != NULL) transport->close_nowait(closing);
}
static int loc_control_sysctl(__unused struct sysctl_oid *oidp, __unused void *arg1,
    __unused int arg2, struct sysctl_req *req) {
    int value, error;
    if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
    lck_mtx_lock(&loc_lock); value = (int)loc_seconds; lck_mtx_unlock(&loc_lock);
    if ((error = SYSCTL_OUT(req, &value, sizeof(value))) != 0) return error;
    if (req->newptr == USER_ADDR_NULL) return 0;
    if (req->newlen != sizeof(value)) return EINVAL;
    if ((error = SYSCTL_IN(req, &value, sizeof(value))) != 0) return error;
    if (value < 0 || value > 300) return EINVAL;
    lck_mtx_lock(&loc_lock);
    if (value != 0 && (loc_transport == NULL || !__atomic_load_n(&loc_owner_ready, __ATOMIC_ACQUIRE))) error = ENXIO;
    else if (value != 0 && (loc_command != 0 || sl_busy(&loc_client) || loc_port != NULL)) error = EBUSY;
    else {
        error = 0;
        if (value != 0) { loc_seconds = (uint32_t)value; loc_command = 1; }
        else if (loc_command == 1 && !sl_busy(&loc_client)) { loc_command = 0; loc_seconds = 0; }
        else if (sl_busy(&loc_client)) loc_command = 2;
        if (loc_command != 0) __atomic_store_n(&loc_work, true, __ATOMIC_RELEASE);
    }
    lck_mtx_unlock(&loc_lock); return error;
}
SYSCTL_PROC(_kern, OID_AUTO, sweet_loc_control,
    CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, 0, 0, loc_control_sysctl, "I",
    "Root only: 0 stops; 1..300 starts one LOC session with that timeout in seconds; default off");
static int loc_status_sysctl(__unused struct sysctl_oid *oidp, __unused void *arg1,
    __unused int arg2, struct sysctl_req *req) {
    char text[2048]; size_t length;
    if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
    if (req->newptr != USER_ADDR_NULL) return EPERM;
    lck_mtx_lock(&loc_lock);
    length = (size_t)snprintf(text, sizeof(text),
        "format=2 configured=%u ready=%u pending=%u state=%u outcome=%u generation=%u session=%u "
        "endpoint_known=%u node=%u port=%u start_accepted=%u gnss_fix=%u stop_acked=%u "
        "session_status=%u send_error=%u qmi_error=%u stop_error=%u malformed=%u ignored=%u records=%u dropped=%u "
        "engine_indications=%u engine_state=%u sv_indications=%u sv_total=%u sv_search=%u sv_track=%u intermediate_indications=%u "
        "reject_source=%u reject_deadline=%u reject_malformed=%u reject_other=%u "
        "reject_last_reason=%u reject_last_flag=%u reject_last_transaction=%u reject_last_message=%u "
        "reject_last_length=%u reject_last_node=%u reject_last_port=%u\n",
        (unsigned)(loc_transport != NULL), (unsigned)__atomic_load_n(&loc_owner_ready, __ATOMIC_RELAXED),
        loc_command, (unsigned)loc_client.state, (unsigned)loc_client.outcome, loc_client.generation,
        (unsigned)loc_client.session, (unsigned)loc_client.endpoint, loc_client.node, loc_client.port,
        (unsigned)loc_client.start_accepted,
        (unsigned)(loc_client.state == SL_DONE && loc_client.outcome == SL_GNSS &&
            loc_client.start_accepted && loc_client.stop_acked && loc_client.satellite),
        (unsigned)loc_client.stop_acked, loc_client.session_status, loc_client.send_error,
        (unsigned)loc_client.qmi_error, loc_client.stop_error, loc_client.malformed, loc_client.ignored,
        loc_count, loc_dropped, loc_client.engine_indications, loc_client.engine_state,
        loc_client.sv_indications, loc_client.sv_total, loc_client.sv_search, loc_client.sv_track,
        loc_client.intermediate_indications,
        loc_client.reject_source, loc_client.reject_deadline, loc_client.reject_malformed, loc_client.reject_other,
        loc_client.reject_last_reason, loc_client.reject_last_flag, loc_client.reject_last_transaction,
        loc_client.reject_last_message, loc_client.reject_last_length, loc_client.reject_last_node,
        loc_client.reject_last_port);
    lck_mtx_unlock(&loc_lock);
    if (length >= sizeof(text)) return EOVERFLOW;
    return SYSCTL_OUT(req, text, length + 1);
}
SYSCTL_PROC(_kern, OID_AUTO, sweet_loc_status,
    CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, 0, 0, loc_status_sysctl, "A",
    "Root-only LOC state; a service announcement or accepted Start is not a GNSS fix");
static int loc_diag_sysctl(__unused struct sysctl_oid *oidp, __unused void *arg1,
    __unused int arg2, struct sysctl_req *req) {
    char text[1024]; size_t length;
    if (!kauth_cred_issuser(kauth_cred_get()) || req->newptr != USER_ADDR_NULL) return EPERM;
    lck_mtx_lock(&loc_lock);
    const uint32_t *type = loc_client.bad_by_type, *why = loc_client.bad_by_reason;
    length = (size_t)snprintf(text, sizeof(text),
        "format=2 generation=%u malformed=%u sv_expanded_indications=%u sv_unknown_status=%u "
        "sv_legacy_indications=%u sv_missing=%u sv_empty=%u sv_peak=%u sv_search_peak=%u sv_track_peak=%u "
        "bad_response=%u bad_position=%u bad_sv=%u bad_engine=%u bad_other=%u "
        "bad_frame=%u bad_response_tlvs=%u bad_response_result=%u "
        "bad_position_tlvs=%u bad_position_fields=%u bad_position_session=%u "
        "bad_position_coordinates=%u bad_position_accuracy=%u "
        "bad_sv_tlvs=%u bad_sv_altitude=%u bad_sv_legacy_size=%u bad_sv_expanded_size=%u "
        "bad_engine_tlvs=%u bad_engine_state=%u last_bad_reason=%u last_bad_flag=%u "
        "last_bad_transaction=%u last_bad_message=%u last_bad_length=%u\n",
        loc_client.generation, loc_client.malformed, loc_client.sv_expanded_indications, loc_client.sv_unknown_status,
        loc_client.sv_legacy_indications, loc_client.sv_missing, loc_client.sv_empty,
        loc_client.sv_peak, loc_client.sv_search_peak, loc_client.sv_track_peak,
        type[SL_BAD_RESPONSE], type[SL_BAD_POSITION], type[SL_BAD_SV], type[SL_BAD_ENGINE], type[SL_BAD_OTHER],
        why[SL_BAD_FRAME], why[SL_BAD_RESPONSE_TLVS], why[SL_BAD_RESPONSE_RESULT],
        why[SL_BAD_POSITION_TLVS], why[SL_BAD_POSITION_FIELDS], why[SL_BAD_POSITION_SESSION],
        why[SL_BAD_POSITION_COORDINATES], why[SL_BAD_POSITION_ACCURACY],
        why[SL_BAD_SV_TLVS], why[SL_BAD_SV_ALTITUDE], why[SL_BAD_SV_LEGACY_SIZE], why[SL_BAD_SV_EXPANDED_SIZE],
        why[SL_BAD_ENGINE_TLVS], why[SL_BAD_ENGINE_STATE], (unsigned)loc_client.bad_last_reason,
        (unsigned)loc_client.bad_last_flag, (unsigned)loc_client.bad_last_transaction,
        (unsigned)loc_client.bad_last_message, loc_client.bad_last_length);
    lck_mtx_unlock(&loc_lock);
    if (length >= sizeof(text)) return EOVERFLOW;
    return SYSCTL_OUT(req, text, length + 1);
}
SYSCTL_PROC(_kern, OID_AUTO, sweet_loc_diag,
    CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, 0, 0, loc_diag_sysctl, "A",
    "Root-only LOC parse diagnostics and rejected headers; contains no location payload");
static int loc_packets_sysctl(__unused struct sysctl_oid *oidp, __unused void *arg1,
    __unused int arg2, struct sysctl_req *req) {
    uint8_t *buffer; size_t length = SL_SNAPSHOT_HEADER; int error;
    if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
    if (req->newptr != USER_ADDR_NULL) return EPERM;
    if (req->oldptr == USER_ADDR_NULL) return SYSCTL_OUT(req, NULL, SL_SNAPSHOT_MAX);
    buffer = kalloc_data(SL_SNAPSHOT_MAX, Z_WAITOK | Z_ZERO);
    if (buffer == NULL) return ENOMEM;
    lck_mtx_lock(&loc_lock);
    for (uint32_t i = 0; i < loc_count; i++) {
        const struct loc_record *r = &loc_records[(loc_head + SL_RECORDS - loc_count + i) % SL_RECORDS];
        uint8_t *p = buffer + length;
        sl_w32(p, r->sequence); sl_w32(p + 4, r->generation); sl_w32(p + 8, r->node);
        sl_w32(p + 12, r->port); sl_w32(p + 16, r->session); sl_w32(p + 20, r->length);
        sl_w64(p + 24, r->received_ms); memcpy(p + SL_RECORD_HEADER, r->bytes, r->length);
        length += SL_RECORD_HEADER + r->length;
    }
    sl_w32(buffer, SL_SNAPSHOT_MAGIC); sl_w32(buffer + 4, 1);
    sl_w32(buffer + 8, loc_client.generation); sl_w32(buffer + 12, loc_count);
    sl_w32(buffer + 16, loc_dropped); sl_w32(buffer + 20, (uint32_t)length);
    lck_mtx_unlock(&loc_lock); error = SYSCTL_OUT(req, buffer, length);
    kfree_data(buffer, SL_SNAPSHOT_MAX); return error;
}
SYSCTL_PROC(_kern, OID_AUTO, sweet_loc_packets,
    CTLTYPE_OPAQUE | CTLFLAG_RD | CTLFLAG_LOCKED, 0, 0, loc_packets_sysctl, "S",
    "Root-only non-destructive SLOC v1 snapshot of validated raw modem LOC packets; contains location data");
