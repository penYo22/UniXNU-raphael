/* SPDX-License-Identifier: BSD-2-Clause */
#define _POSIX_C_SOURCE 200809L
/* Synthetic local tests only: no actual Darwin sysctl or modem. */
#define main loc_native_fixture_main
#include "test_loc_native.c"
#undef main
#define main loc_cli_entry
#include "loc_cli.c"
#undef main
#include <limits.h>

static struct cli_options valid_options(void) {
    char *argv[] = {"loc-native", "--start", "120", "--out", "/private/new-result.json",
        "--expect-kernel", "4ee03dd7-8725-3eb7-8da0-b7117a2353e4",
        "--expect-boot", "4c0eb019-0f4c-4ae3-afbf-4214ad49a6c4"};
    struct cli_options options;
    CHECK(!cli_parse((int)(sizeof(argv) / sizeof(argv[0])), argv, &options));
    return options;
}
static void cli_parameter_tests(void) {
    struct cli_options options;
    char *noargs[] = {"loc-native"};
    CHECK(!cli_parse(1, noargs, &options)); CHECK(!options.start && !options.output);
    char *status[] = {"loc-native", "--status"};
    CHECK(!cli_parse(2, status, &options)); CHECK(!options.start && options.status);
    char *help[] = {"loc-native", "--help"};
    CHECK(!cli_parse(2, help, &options)); CHECK(options.help);
    options = valid_options();
    CHECK(options.start && options.seconds == 120);
    CHECK(!strcmp(options.kernel, "4EE03DD7-8725-3EB7-8DA0-B7117A2353E4"));
    const char *bad_seconds[] = {"", "0", "301", "-1", "+1", " 1", "1x", "999999999999999999999999"};
    unsigned seconds;
    for (size_t i = 0; i < sizeof(bad_seconds) / sizeof(bad_seconds[0]); i++)
        CHECK(cli_seconds(bad_seconds[i], &seconds) == EINVAL);
    CHECK(!cli_seconds("1", &seconds) && seconds == 1);
    CHECK(!cli_seconds("300", &seconds) && seconds == 300);
    char uuid[37];
    CHECK(cli_uuid("00000000-0000-0000-0000-000000000000", uuid) == EINVAL);
    CHECK(cli_uuid("4EE03DD7_8725-3EB7-8DA0-B7117A2353E4", uuid) == EINVAL);
    CHECK(cli_uuid("4EE03DD7-8725-3EB7-8DA0-B7117A2353EZ", uuid) == EINVAL);
    char *cases[][12] = {
        {"loc-native", "--out", "/tmp/result"},
        {"loc-native", "--start", "1"},
        {"loc-native", "--start", "1", "--status"},
        {"loc-native", "--status", "--status"},
        {"loc-native", "--help", "--status"},
        {"loc-native", "--start", "1", "--start", "2"},
        {"loc-native", "--start", "1", "--out", "relative"},
        {"loc-native", "--expect-kernel", "4EE03DD7-8725-3EB7-8DA0-B7117A2353E4"},
        {"loc-native", "--unknown"},
        {"loc-native", "--start"},
        {"loc-native", "--out"},
        {"loc-native", "--expect-kernel"},
        {"loc-native", "--expect-boot"}
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        int argc = 0; while (cases[i][argc]) argc++;
        CHECK(cli_parse(argc, cases[i], &options) == EINVAL);
    }
    CHECK(cli_parse(0, noargs, &options) == EINVAL);
    CHECK(cli_parse(1, noargs, NULL) == EINVAL);
}
static int cli_test_signal_sleep(void *opaque, unsigned milliseconds) {
    cli_signal(SIGINT);
    return mock_sleep(opaque, milliseconds);
}
static int cli_test_signal_status(void *opaque, void *out, size_t capacity, size_t *length) {
    struct mock *m = opaque;
    int e = mock_status(opaque, out, capacity, length);
    if (m->reads == 5) cli_signal(SIGTERM); /* Core post-cleanup publication gate. */
    return e;
}
static void cli_cancellation_tests(void) {
    struct mock m; struct ln_result result; struct cli_audit audit;
    struct ln_backend inner = backend(&m, STUCK, 0);
    inner.sleep_ms = cli_test_signal_sleep;
    struct ln_backend b = cli_audited(&audit, &inner);
    cli_cancelled = 0;
    CHECK(ln_run_session_with_abort(&b, 1, cli_abort, (void *)&cli_cancelled, &result) == ECANCELED);
    CHECK(m.starts == 1 && m.stops == 1 && result.cleanup_confirmed);
    CHECK(audit.start_attempts == 1 && audit.stop_attempts == 1 && audit.first_length && audit.snapshot_length);
    native_absent_position(&result);
    CHECK(cli_audit_control(&audit, 1) == EALREADY && m.starts == 1);

    inner = backend(&m, NORMAL, 0); b = cli_audited(&audit, &inner);
    cli_cancelled = 1;
    CHECK(ln_run_session_with_abort(&b, 1, cli_abort, (void *)&cli_cancelled, &result) == ECANCELED);
    CHECK(!m.starts && !m.stops && !audit.status_reads);

    inner = backend(&m, NORMAL, 0); inner.read_status = cli_test_signal_status;
    b = cli_audited(&audit, &inner); cli_cancelled = 0;
    CHECK(ln_run_session_with_abort(&b, 1, cli_abort, (void *)&cli_cancelled, &result) == ECANCELED);
    CHECK(m.starts == 1 && !m.stops && result.cleanup_confirmed);
    CHECK(result.start_ack && result.stop_ack && result.final_position);
    native_absent_position(&result);

    inner = backend(&m, STUCK, 0); b = cli_audited(&audit, &inner); cli_cancelled = 0;
    CHECK(ln_run_session_with_abort(&b, 1, cli_abort, (void *)&cli_cancelled, &result) == ETIMEDOUT);
    CHECK(m.starts == 1 && m.stops == 1 && result.cleanup_confirmed);
    native_absent_position(&result);

    const int primary[] = {EIO, EBUSY, ETIMEDOUT, ECANCELED};
    for (size_t i = 0; i < sizeof(primary) / sizeof(primary[0]); i++) {
        result = (struct ln_result){.verified=true, .position={.valid=true,.latitude=12.25}};
        CHECK(cli_publication_gate(primary[i], ESTALE, EBADF, &cli_cancelled, &result) == primary[i]);
        native_absent_position(&result);
    }
    cli_cancelled = 1;
    result = (struct ln_result){.verified=true, .position={.valid=true}};
    CHECK(cli_publication_gate(0, 0, 0, &cli_cancelled, &result) == ECANCELED);
    native_absent_position(&result);
    cli_cancelled = 0;
    result = (struct ln_result){.verified=true, .position={.valid=true}};
    CHECK(cli_publication_gate(0, ESTALE, EBADF, &cli_cancelled, &result) == ESTALE);
    native_absent_position(&result);
}
static unsigned writer_calls, sync_calls, close_calls;
static int writer_mode, sync_error, close_error;
static char written[81920]; static size_t written_length;
static ssize_t fake_writer(int fd, const void *raw, size_t length) {
    (void)fd; writer_calls++;
    if (writer_mode == 1 && writer_calls == 1) { errno = EINTR; return -1; }
    if (writer_mode == 2 && writer_calls > 1) { errno = ENOSPC; return -1; }
    if (writer_mode == 3) return 0;
    if (writer_mode == 4) return (ssize_t)(length + 1);
    size_t n = length > 3 ? 3 : length;
    CHECK(written_length + n <= sizeof(written));
    memcpy(written + written_length, raw, n); written_length += n;
    return (ssize_t)n;
}
static int fake_sync(int fd) { (void)fd; sync_calls++; errno = sync_error; return sync_error ? -1 : 0; }
static int fake_close(int fd) { (void)fd; close_calls++; errno = close_error; return close_error ? -1 : 0; }
static void reset_writer(int mode, int sync_failure, int close_failure) {
    writer_calls = sync_calls = close_calls = 0; written_length = 0;
    writer_mode = mode; sync_error = sync_failure; close_error = close_failure;
}
static void cli_output_tests(void) {
    reset_writer(1, 0, 0);
    CHECK(!cli_output_finish(99, "abcdefgh", 8, fake_writer, fake_sync, fake_close));
    CHECK(written_length == 8 && !memcmp(written, "abcdefgh", 8));
    CHECK(writer_calls == 4 && sync_calls == 1 && close_calls == 1);
    reset_writer(2, 0, EBADF);
    CHECK(cli_output_finish(99, "abcdefgh", 8, fake_writer, fake_sync, fake_close) == ENOSPC);
    CHECK(!sync_calls && close_calls == 1 && written_length == 3);
    reset_writer(3, 0, 0);
    CHECK(cli_output_finish(99, "abcdefgh", 8, fake_writer, fake_sync, fake_close) == EIO);
    CHECK(!sync_calls && close_calls == 1);
    reset_writer(4, 0, 0);
    CHECK(cli_output_finish(99, "abcdefgh", 8, fake_writer, fake_sync, fake_close) == EIO);
    reset_writer(0, EIO, EBADF);
    CHECK(cli_output_finish(99, "abcdefgh", 8, fake_writer, fake_sync, fake_close) == EIO);
    CHECK(sync_calls == 1 && close_calls == 1);
    reset_writer(0, 0, EBADF);
    CHECK(cli_output_finish(99, "abcdefgh", 8, fake_writer, fake_sync, fake_close) == EBADF);

    char directory[] = "/tmp/loc-cli-output-fixture-XXXXXX";
    CHECK(mkdtemp(directory));
    char path[256], link[256];
    CHECK(snprintf(path, sizeof(path), "%s/result.json", directory) > 0);
    CHECK(snprintf(link, sizeof(link), "%s/link.json", directory) > 0);
    int fd = -1;
    CHECK(!cli_output_open(path, &fd));
    struct stat info;
    CHECK(!fstat(fd, &info) && (info.st_mode & 0777) == 0600 && S_ISREG(info.st_mode));
    CHECK(!cli_output_finish(fd, "{\"fixture\":true}\n", 17, write, fsync, close));
    CHECK(cli_output_open(path, &fd) == EEXIST);
    CHECK(!symlink("result.json", link));
    CHECK(cli_output_open(link, &fd) != 0);
    CHECK(!unlink(link)); CHECK(!unlink(path)); CHECK(!rmdir(directory));
}
static void cli_json_tests(void) {
    struct mock m; struct ln_result result; struct cli_audit audit;
    struct ln_backend inner = backend(&m, NORMAL, 0);
    struct ln_backend b = cli_audited(&audit, &inner);
    cli_cancelled = 0;
    CHECK(!ln_run_session_with_abort(&b, 1, cli_abort, (void *)&cli_cancelled, &result));
    struct cli_options options = valid_options();
    char json[81920]; size_t length = 0;
    CHECK(!cli_result_json(json, sizeof(json), &options, 0, 0, 0, &result, &audit, &length));
    CHECK(length == strlen(json) && strstr(json, "\"latitude\":12.25") && strstr(json, "\"longitude\":-45.5"));
    CHECK(strstr(json, "\"verified\": true") && strstr(json, "\"last_snapshot_hex\": \"534c4f43"));
    CHECK(!cli_result_json(json, sizeof(json), &options, EIO, 0, 0, &result, &audit, &length));
    CHECK(strstr(json, "\"position\": null") && !strstr(json, "latitude") && strstr(json, "\"verified\": false"));
    CHECK(cli_result_json(json, 32, &options, 0, 0, 0, &result, &audit, &length) == EOVERFLOW);
    result.position.latitude = NAN;
    CHECK(cli_result_json(json, sizeof(json), &options, 0, 0, 0, &result, &audit, &length) == EINVAL);
}
int main(void) {
    cli_parameter_tests(); cli_cancellation_tests(); cli_output_tests(); cli_json_tests();
    printf("loc-cli synthetic tests: %u checks passed; no Darwin sysctl/modem/network invoked\n", atomic_load(&checks));
    return 0;
}
