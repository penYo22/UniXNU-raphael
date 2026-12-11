/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef LOC_NATIVE_H
#define LOC_NATIVE_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define LN_MAX_PACKET 4096u
#define LN_MAX_RECORDS 8u
#define LN_MAX_SNAPSHOT (24u + LN_MAX_RECORDS * (32u + LN_MAX_PACKET))
#define LN_MAX_STATUS 2048u

/* These are the local SLOC ABI, never Apple GPSD wire enumerations. */
enum ln_state { LN_OFF, LN_LOOKUP, LN_REGISTER_READY, LN_REGISTER_WAIT,
    LN_START_READY, LN_START_WAIT, LN_RUNNING, LN_STOP_READY, LN_STOP_WAIT,
    LN_DONE, LN_FAILED };
enum ln_outcome { LN_NONE, LN_GNSS, LN_POSITION, LN_STOPPED, LN_TIMEOUT,
    LN_SERVER_GONE, LN_TRANSPORT_DOWN, LN_QMI_ERROR, LN_SEND_ERROR,
    LN_POSITION_ERROR };
struct ln_status {
    uint32_t format, configured, ready, pending, state, outcome, generation,
        session, endpoint_known, node, port, start_accepted, gnss_fix, stop_acked,
        session_status, send_error, qmi_error, stop_error, malformed, ignored,
        records, dropped, engine_indications, engine_state, sv_indications,
        sv_total, sv_search, sv_track, intermediate_indications, reject_source, reject_deadline,
        reject_malformed, reject_other, reject_last_reason, reject_last_flag,
        reject_last_transaction, reject_last_message, reject_last_length,
        reject_last_node, reject_last_port;
};
struct ln_position {
    bool valid, has_uncertainty, has_utc, satellite_used;
    uint32_t session_status;
    double latitude, longitude;
    float horizontal_uncertainty_m;
    uint64_t utc_ms; /* Optional modem field; not synthesized from receipt time. */
};
struct ln_record {
    uint32_t sequence, generation, node, port, session;
    uint64_t received_ms; /* Kernel mach_absolute_time converted to milliseconds. */
    const uint8_t *packet; /* Borrowed from the snapshot input; do not retain. */
    size_t packet_length;
    uint8_t flag;
    uint16_t transaction, message, result, error;
};
struct ln_snapshot {
    uint32_t generation, count, dropped;
    struct ln_record records[LN_MAX_RECORDS];
};

/* Pure bounded decoders: return 0 or errno, clear output on any failure.
 * They never mark replay data as a live fix or perform I/O. Unknown TLVs are
 * allowed; all duplicate TLV tags, malformed lengths and known wrong widths
 * are rejected. Node zero and session zero are valid. */
int ln_parse_status(const void *data, size_t length, struct ln_status *out);
int ln_decode_position(const void *packet, size_t length, uint8_t expected_session,
    struct ln_position *out);
int ln_parse_snapshot(const void *data, size_t length, struct ln_snapshot *out);

/* Callbacks return 0 or a positive errno. Reads are bounded/nonblocking.
 * now_ms must be monotonic and, for a live kernel backend, use the same
 * mach_absolute_time millisecond epoch as SLOC received_ms, not continuous
 * time or UTC. Callbacks must not reenter this controller.
 * exclusive_owner asserts that a cooperating-process exclusive lock is held
 * across this entire call, including cleanup. It does not fix the kernel
 * integer control ABI's lack of atomic compare-and-stop against other root
 * callers. No service listener or user-controlled sysctl name is exposed. */
struct ln_backend {
    void *context;
    int (*read_status)(void *, void *, size_t, size_t *);
    int (*read_snapshot)(void *, void *, size_t, size_t *);
    int (*control)(void *, unsigned seconds);
    uint64_t (*now_ms)(void *);
    int (*sleep_ms)(void *, unsigned);
    bool exclusive_owner;
};
struct ln_result {
    bool verified, cleanup_confirmed, start_ack, stop_ack, final_position;
    uint32_t generation, records_seen, dropped;
    int cleanup_error;
    struct ln_position position; /* Only present when verified is true. */
};
/* One bounded single-fix session (1..300 s), never automatic restart.
 * verified needs the owned generation, coherent status/snapshot/status,
 * satellite final report, real successful Start+Stop responses and DONE/GNSS.
 * Ring overwrite is conservatively rejected, even if earlier records were
 * observed. Conflict, replay, errors or missing evidence never verify.
 * On generation conflict no STOP is written; cleanup can remain unconfirmed.
 * A successful mock test is not hardware or CoreLocation confirmation. */
int ln_run_session(const struct ln_backend *backend, unsigned seconds,
    struct ln_result *out);
/* Same controller with an optional bounded/nonblocking abort check. Its context
 * is independent of backend->context. Return 0 to continue or a positive errno
 * (normally ECANCELED/ETIMEDOUT) to abort; negative values become EIO.
 * Checks occur before the initial read, before START, at normal polls, and at
 * the pre/post-cleanup success gates. Cleanup itself never calls check_abort.
 * Before START an abort performs no control write. After START it preserves the
 * abort errno while performing the same ownership-aware cleanup; cleanup_error
 * is separate. A late abort never returns verified coordinates. Existing errors
 * are not replaced by a later abort. NULL is identical to ln_run_session().
 * The check must not reenter this controller or alter its backend/ownership. */
int ln_run_session_with_abort(const struct ln_backend *backend, unsigned seconds,
    int (*check_abort)(void *), void *abort_context, struct ln_result *out);
#endif
