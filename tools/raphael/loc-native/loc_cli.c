/* SPDX-License-Identifier: BSD-2-Clause */
/* One explicit local LOC diagnostic session. No Apple provider or daemon. */
#define _POSIX_C_SOURCE 200809L
#include "loc_native.h"
#include "loc_darwin.h"
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <math.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#ifdef __APPLE__
#include <sys/sysctl.h>
#endif

struct cli_options {
    bool start, status, help;
    unsigned seconds;
    const char *output;
    char kernel[37], boot[37];
};
static volatile sig_atomic_t cli_cancelled;
static void cli_signal(int number) { (void)number; cli_cancelled = 1; }
static int cli_abort(void *opaque) {
    const volatile sig_atomic_t *cancelled = opaque;
    return *cancelled ? ECANCELED : 0;
}
static int cli_uuid(const char *text, char out[37]) {
    if (!text || strlen(text) != 36) return EINVAL;
    for (unsigned i = 0; i < 36; i++) {
        unsigned char c = (unsigned char)text[i];
        if (i == 8 || i == 13 || i == 18 || i == 23) {
            if (c != '-') return EINVAL;
        } else if (c >= 'a' && c <= 'f') c = (unsigned char)(c - 'a' + 'A');
        else if (!((c >= '0' && c <= '9') || (c >= 'A' && c <= 'F'))) return EINVAL;
        out[i] = (char)c;
    }
    out[36] = 0;
    if (!strcmp(out, "00000000-0000-0000-0000-000000000000")) return EINVAL;
    return 0;
}
static int cli_seconds(const char *text, unsigned *seconds) {
    unsigned value = 0;
    if (!text || !*text) return EINVAL;
    for (const unsigned char *p = (const unsigned char *)text; *p; p++) {
        if (*p < '0' || *p > '9' || value > 300) return EINVAL;
        value = value * 10u + (unsigned)(*p - '0');
    }
    if (!value || value > 300) return EINVAL;
    *seconds = value;
    return 0;
}
static int cli_parse(int argc, char **argv, struct cli_options *out) {
    struct cli_options value = {0};
    if (!out || argc < 1 || !argv) return EINVAL;
    for (int i = 1; i < argc; i++) {
        const char *arg = argv[i];
        if (!strcmp(arg, "--help")) {
            if (argc != 2) return EINVAL;
            value.help = true;
        } else if (!strcmp(arg, "--status")) {
            if (value.status || value.start) return EINVAL;
            value.status = true;
        } else if (!strcmp(arg, "--start")) {
            if (value.start || value.status || ++i == argc || cli_seconds(argv[i], &value.seconds)) return EINVAL;
            value.start = true;
        } else if (!strcmp(arg, "--out")) {
            if (value.output || ++i == argc || !argv[i][0] || argv[i][0] != '/') return EINVAL;
            value.output = argv[i];
        } else if (!strcmp(arg, "--expect-kernel")) {
            if (value.kernel[0] || ++i == argc || cli_uuid(argv[i], value.kernel)) return EINVAL;
        } else if (!strcmp(arg, "--expect-boot")) {
            if (value.boot[0] || ++i == argc || cli_uuid(argv[i], value.boot)) return EINVAL;
        } else return EINVAL;
    }
    if (value.start) {
        if (!value.output || !value.kernel[0] || !value.boot[0]) return EINVAL;
    } else if (value.output || value.kernel[0] || value.boot[0]) return EINVAL;
    *out = value;
    return 0;
}
static int cli_raw_sysctl(const char *name, void *out, size_t capacity, size_t *length) {
#if defined(__APPLE__) && !defined(LOC_CLI_HOST_TEST)
    size_t n = capacity;
    if (sysctlbyname(name, out, &n, NULL, 0) == -1) return errno;
    if (n > capacity) return EOVERFLOW;
    *length = n;
    return 0;
#else
    (void)name; (void)out; (void)capacity; (void)length;
    return ENOTSUP;
#endif
}
static int cli_read_status(struct ln_status *out) {
    unsigned char raw[LN_MAX_STATUS]; size_t n = 0;
    int e = cli_raw_sysctl("kern.sweet_loc_status", raw, sizeof(raw), &n);
    return e ? e : ln_parse_status(raw, n, out);
}
static int cli_identity(const struct cli_options *options) {
    static const char *const names[] = {"kern.uuid", "kern.bootsessionuuid"};
    const char *expected[] = {options->kernel, options->boot};
    for (unsigned i = 0; i < 2; i++) {
        char raw[64], normalized[37]; size_t n = 0;
        int e = cli_raw_sysctl(names[i], raw, sizeof(raw), &n);
        if (e) return e;
        if (n != 37 || raw[36] || cli_uuid(raw, normalized)) return EINVAL;
        if (strcmp(normalized, expected[i])) return ESTALE;
    }
    return 0;
}
struct cli_audit {
    struct ln_backend inner;
    unsigned start_attempts, stop_attempts, status_reads, snapshot_reads;
    unsigned char first_status[LN_MAX_STATUS], last_status[LN_MAX_STATUS], snapshot[LN_MAX_SNAPSHOT];
    size_t first_length, last_length, snapshot_length;
};
static int cli_audit_status(void *opaque, void *out, size_t capacity, size_t *length) {
    struct cli_audit *a = opaque;
    int e = a->inner.read_status(a->inner.context, out, capacity, length);
    a->status_reads++;
    if (!e && *length <= capacity && *length <= sizeof(a->last_status)) {
        memcpy(a->last_status, out, *length); a->last_length = *length;
        if (!a->first_length) { memcpy(a->first_status, out, *length); a->first_length = *length; }
    }
    return e;
}
static int cli_audit_snapshot(void *opaque, void *out, size_t capacity, size_t *length) {
    struct cli_audit *a = opaque;
    int e = a->inner.read_snapshot(a->inner.context, out, capacity, length);
    a->snapshot_reads++;
    if (!e && *length <= capacity && *length <= sizeof(a->snapshot)) {
        memcpy(a->snapshot, out, *length); a->snapshot_length = *length;
    }
    return e;
}
static int cli_audit_control(void *opaque, unsigned seconds) {
    struct cli_audit *a = opaque;
    if (seconds) { if (a->start_attempts++) return EALREADY; }
    else a->stop_attempts++;
    return a->inner.control(a->inner.context, seconds);
}
static uint64_t cli_audit_now(void *opaque) {
    struct cli_audit *a = opaque; return a->inner.now_ms(a->inner.context);
}
static int cli_audit_sleep(void *opaque, unsigned milliseconds) {
    struct cli_audit *a = opaque; return a->inner.sleep_ms(a->inner.context, milliseconds);
}
static struct ln_backend cli_audited(struct cli_audit *audit, const struct ln_backend *inner) {
    memset(audit, 0, sizeof(*audit)); audit->inner = *inner;
    return (struct ln_backend){audit, cli_audit_status, cli_audit_snapshot,
        cli_audit_control, cli_audit_now, cli_audit_sleep, inner->exclusive_owner};
}
static int cli_output_open(const char *path, int *out) {
    int fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd == -1) return errno;
    struct stat info;
    int e = 0;
    if (fstat(fd, &info) == -1) e = errno;
    else if (!S_ISREG(info.st_mode) || info.st_uid != geteuid() || info.st_nlink != 1) e = EPERM;
    else if (fchmod(fd, 0600) == -1) e = errno;
    if (e) { (void)close(fd); return e; }
    *out = fd;
    return 0;
}
struct cli_text { char *data; size_t used, capacity; int error; };
static void cli_append(struct cli_text *text, const char *format, ...) {
    if (text->error) return;
    va_list ap; va_start(ap, format);
    int n = vsnprintf(text->data + text->used, text->capacity - text->used, format, ap);
    va_end(ap);
    if (n < 0 || (size_t)n >= text->capacity - text->used) { text->error = EOVERFLOW; return; }
    text->used += (size_t)n;
}
static void cli_hex(struct cli_text *text, const unsigned char *raw, size_t length) {
    static const char digits[] = "0123456789abcdef";
    if (text->error) return;
    if (text->capacity - text->used < 3 || length > (text->capacity - text->used - 3) / 2) {
        text->error = EOVERFLOW; return;
    }
    text->data[text->used++] = '"';
    for (size_t i = 0; i < length; i++) {
        text->data[text->used++] = digits[raw[i] >> 4];
        text->data[text->used++] = digits[raw[i] & 15];
    }
    text->data[text->used++] = '"'; text->data[text->used] = 0;
}
static void cli_suppress(struct ln_result *result) {
    result->verified = false; memset(&result->position, 0, sizeof(result->position));
}
static int cli_publication_gate(int error, int identity_error, int close_error,
    const volatile sig_atomic_t *cancelled, struct ln_result *result) {
    if (!error && identity_error) error = identity_error;
    if (!error && close_error) error = close_error;
    if (!error && *cancelled) error = ECANCELED;
    if (error) cli_suppress(result);
    return error;
}
static int cli_result_json(char *buffer, size_t capacity, const struct cli_options *options,
    int error, int identity_error, int close_error, const struct ln_result *result,
    const struct cli_audit *audit, size_t *length) {
    struct cli_text text = {buffer, 0, capacity, 0};
    bool verified = !error && result->verified;
    if (verified && (!result->position.valid || !isfinite(result->position.latitude) ||
        !isfinite(result->position.longitude) || result->position.latitude < -90 ||
        result->position.latitude > 90 || result->position.longitude < -180 ||
        result->position.longitude > 180 || (result->position.has_uncertainty &&
        (!isfinite(result->position.horizontal_uncertainty_m) || result->position.horizontal_uncertainty_m < 0)))) return EINVAL;
    cli_append(&text, "{\n  \"schema_version\": 1,\n  \"scope\": \"qualcomm_qmi_loc_diagnostic\",\n"
        "  \"apple_provider_implemented_by_this_tool\": false,\n  \"error\": %d,\n"
        "  \"post_identity_error\": %d,\n  \"backend_close_error\": %d,\n"
        "  \"expected_kernel_uuid\": \"%s\",\n  \"expected_boot_uuid\": \"%s\",\n"
        "  \"requested_seconds\": %u,\n  \"start_control_attempts\": %u,\n  \"stop_control_attempts\": %u,\n"
        "  \"status_reads\": %u,\n  \"snapshot_reads\": %u,\n  \"verified\": %s,\n"
        "  \"cleanup_confirmed\": %s,\n  \"cleanup_error\": %d,\n  \"start_ack\": %s,\n"
        "  \"stop_ack\": %s,\n  \"final_position\": %s,\n  \"generation\": %u,\n"
        "  \"records_seen\": %u,\n  \"dropped\": %u,\n  \"position\": ",
        error, identity_error, close_error, options->kernel, options->boot, options->seconds,
        audit->start_attempts, audit->stop_attempts, audit->status_reads, audit->snapshot_reads,
        verified ? "true" : "false", result->cleanup_confirmed ? "true" : "false", result->cleanup_error,
        result->start_ack ? "true" : "false", result->stop_ack ? "true" : "false",
        result->final_position ? "true" : "false", result->generation, result->records_seen, result->dropped);
    if (verified) {
        cli_append(&text, "{\"latitude\":%.17g,\"longitude\":%.17g,\"satellite_used\":%s,\"horizontal_uncertainty_m\":",
            result->position.latitude, result->position.longitude, result->position.satellite_used ? "true" : "false");
        if (result->position.has_uncertainty) cli_append(&text, "%.9g", (double)result->position.horizontal_uncertainty_m);
        else cli_append(&text, "null");
        cli_append(&text, ",\"utc_ms\":");
        if (result->position.has_utc) cli_append(&text, "%" PRIu64, result->position.utc_ms);
        else cli_append(&text, "null");
        cli_append(&text, "}");
    } else cli_append(&text, "null");
    cli_append(&text, ",\n  \"first_status_hex\": "); cli_hex(&text, audit->first_status, audit->first_length);
    cli_append(&text, ",\n  \"last_status_hex\": "); cli_hex(&text, audit->last_status, audit->last_length);
    cli_append(&text, ",\n  \"last_snapshot_hex\": "); cli_hex(&text, audit->snapshot, audit->snapshot_length);
    cli_append(&text, "\n}\n");
    *length = text.used;
    return text.error;
}
typedef ssize_t (*cli_write_fn)(int, const void *, size_t);
static int cli_write_all(int fd, const char *data, size_t length, cli_write_fn writer) {
    size_t done = 0;
    while (done < length) {
        ssize_t n = writer(fd, data + done, length - done);
        if (n == -1) { if (errno == EINTR) continue; return errno ? errno : EIO; }
        if (n <= 0 || (size_t)n > length - done) return EIO;
        done += (size_t)n;
    }
    return 0;
}
static int cli_output_finish(int fd, const char *data, size_t length,
    cli_write_fn writer, int (*syncer)(int), int (*closer)(int)) {
    int error = cli_write_all(fd, data, length, writer);
    if (!error && syncer(fd) == -1) error = errno ? errno : EIO;
    if (closer(fd) == -1 && !error) error = errno ? errno : EIO;
    return error;
}
static const char cli_usage[] =
    "Usage: loc-native [--status]\n"
    "       loc-native --start 1..300 --out /new/private/result.json\n"
    "         --expect-kernel UUID --expect-boot UUID\n"
    "Default reads status only; no lock, file creation or control write.\n"
    "START performs one real QMI LOC request with bounded cleanup. Not a CoreLocation provider.\n";
#ifndef LOC_CLI_NO_MAIN
int main(int argc, char **argv) {
    struct cli_options options;
    int error = cli_parse(argc, argv, &options);
    if (error) { (void)fputs(cli_usage, stderr); return 2; }
    if (options.help) return fputs(cli_usage, stdout) == EOF ? 1 : 0;
    if (geteuid() != 0) { (void)fputs("loc-native: root required\n", stderr); return 1; }
    if (!options.start) {
        struct ln_status status;
        error = cli_read_status(&status);
        if (error) { (void)fprintf(stderr, "loc-native: status error=%d\n", error); return 1; }
        return printf("{\"mode\":\"read_only\",\"configured\":%u,\"ready\":%u,\"pending\":%u,"
            "\"state\":%u,\"outcome\":%u,\"generation\":%u,\"start_accepted\":%u,\"gnss_fix\":%u,"
            "\"stop_acked\":%u,\"send_error\":%u,\"qmi_error\":%u,\"stop_error\":%u,\"records\":%u,\"dropped\":%u}\n",
            status.configured, status.ready, status.pending, status.state, status.outcome, status.generation,
            status.start_accepted, status.gnss_fix, status.stop_acked, status.send_error, status.qmi_error,
            status.stop_error, status.records, status.dropped) < 0 || fflush(stdout) == EOF ? 1 : 0;
    }
    if ((error = cli_identity(&options)) != 0) {
        (void)fprintf(stderr, "loc-native: pre-START identity error=%d\n", error); return 1;
    }
    int output = -1;
    if ((error = cli_output_open(options.output, &output)) != 0) {
        (void)fprintf(stderr, "loc-native: exclusive output error=%d; no START\n", error); return 1;
    }
    struct sigaction action = {0}, old_int, old_term;
    action.sa_handler = cli_signal; sigemptyset(&action.sa_mask);
    bool signals_installed = false;
    if (sigaction(SIGINT, &action, &old_int) == -1) error = errno;
    else if (sigaction(SIGTERM, &action, &old_term) == -1) {
        error = errno; (void)sigaction(SIGINT, &old_int, NULL);
    } else signals_installed = true;
    struct ln_darwin context;
    struct ln_backend inner;
    struct ln_result result = {0};
    struct cli_audit audit = {0};
    bool opened = false;
    if (!error) { error = ln_darwin_open(&context, &inner); opened = !error; }
    if (opened) {
        struct ln_backend backend = cli_audited(&audit, &inner);
        error = ln_run_session_with_abort(&backend, options.seconds, cli_abort,
            (void *)&cli_cancelled, &result);
    }
    int identity_error = cli_identity(&options);
    int close_error = opened ? ln_darwin_close(&context, &inner) : 0;
    sigset_t blocked, previous;
    sigemptyset(&blocked); sigaddset(&blocked, SIGINT); sigaddset(&blocked, SIGTERM);
    bool masked = sigprocmask(SIG_BLOCK, &blocked, &previous) == 0;
    if (!masked && !error) error = errno;
    error = cli_publication_gate(error, identity_error, close_error, &cli_cancelled, &result);
    char json[81920]; size_t length = 0;
    int output_error = cli_result_json(json, sizeof(json), &options, error, identity_error,
        close_error, &result, &audit, &length);
    if (!output_error) output_error = cli_output_finish(output, json, length, write, fsync, close);
    else (void)close(output);
    /* The final gate while signals are blocked is the cancellation
     * linearization point. Later signals cannot revoke an already committed
     * private result; they are delivered when the original mask is restored. */
    if (masked) (void)sigprocmask(SIG_SETMASK, &previous, NULL);
    if (signals_installed) {
        (void)sigaction(SIGINT, &old_int, NULL); (void)sigaction(SIGTERM, &old_term, NULL);
    }
    bool verified = !error && !output_error && result.verified;
    int printed = printf("{\"mode\":\"single_session\",\"verified\":%s,\"error\":%d,\"cleanup_error\":%d,"
        "\"output_error\":%d,\"generation\":%u,\"start_control_attempts\":%u}\n",
        verified ? "true" : "false", error, result.cleanup_error, output_error,
        result.generation, audit.start_attempts);
    return !verified || printed < 0 || fflush(stdout) == EOF ? 1 : 0;
}
#endif
