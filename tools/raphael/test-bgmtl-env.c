/* Host regression harness. Production logic is included, never reimplemented. */
#define _CRT_SECURE_NO_WARNINGS 1
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Darwin is LP64; native Windows is LLP64. Keep pointer-valued syscall args. */
#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wkeyword-macro"
#endif
#define long intptr_t
#include "bgmtl_env.host.c"
#undef long
#if defined(__clang__)
#pragma clang diagnostic pop
#endif
#ifndef SYS_unlink
#define SYS_unlink 10
#endif

#define CUR "AAAAAAAA-BBBB-CCCC-DDDD-EEEEEEEEEEEE"
#define CUR_LOWER "aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee"
#define OLD "11111111-2222-3333-4444-555555555555"
#define LEGACY "the previous Metal launch of this boot never became healthy (bgmtl-env)\n"
#define AUTO_OLD "bgmtl-env auto-off boot=" OLD "\n"
#define AUTO_CUR "bgmtl-env auto-off boot=" CUR "\n"
#define STATE_OLD "alive=0 boot=" OLD "\n"
#define STATE_CUR "alive=0 boot=" CUR "\n"
#define INJECT "/usr/local/lib/bgmtl/bgmtl-inject.dylib"
#define AIR "/usr/local/lib/bgmtl/libbgair.dylib"
#define DRM "/usr/local/lib/bgmtl/libdrm.2.dylib"
#define ENVLOG "/private/var/tmp/bgmtl-env.log"

typedef intptr_t I;
struct mock_file {
    const char *path;
    char data[2048];
    size_t length, position;
    I flags;
    int present;
};
static struct mock_file mock_files[24];
static const char *mock_case = "initialization";
static const char *mock_uuid, *mock_gpu, *mock_args;
static int mock_unlink_error, mock_off_read_error, mock_off_open_error;
static int mock_state_read_error, mock_state_write_error, mock_state_close_error;
static size_t mock_write_limit;
static size_t mock_read_limit;
static int mock_unlinks, mock_writes, mock_mutations, mock_selects;
static int mock_ready_after, mock_passed;

static void
mock_check(int ok, const char *expression, int line)
{
    if (!ok) {
        fprintf(stderr, "FAIL [%s] line %d: %s\n", mock_case, line, expression);
        exit(1);
    }
}
#define CHECK(x) mock_check(!!(x), #x, __LINE__)

static int
mock_find(const char *path, int create)
{
    int vacant = -1;
    for (int i = 0; i < 24; i++) {
        if (mock_files[i].path && strcmp(mock_files[i].path, path) == 0) return i;
        if (!mock_files[i].path && vacant < 0) vacant = i;
    }
    if (!create) return -1;
    CHECK(vacant >= 0);
    mock_files[vacant].path = path;
    return vacant;
}

static void
mock_put(const char *path, const char *value)
{
    int i = mock_find(path, 1);
    size_t n = strlen(value);
    CHECK(n < sizeof(mock_files[i].data));
    memcpy(mock_files[i].data, value, n + 1);
    mock_files[i].length = n;
    mock_files[i].position = 0;
    mock_files[i].present = 1;
}

static const char *
mock_get(const char *path)
{
    int i = mock_find(path, 0);
    return i >= 0 && mock_files[i].present ? mock_files[i].data : NULL;
}

static void
mock_equal(const char *path, const char *value)
{
    const char *actual = mock_get(path);
    CHECK(actual != NULL);
    CHECK(strcmp(actual, value) == 0);
}

static const char *
mock_sysctl_value(int key)
{
    if (key == 1) return mock_uuid;
    if (key == 2) {
        if (mock_ready_after >= 0 && mock_selects >= mock_ready_after)
            return "state=on level=1";
        return mock_gpu;
    }
    if (key == 3) return mock_args;
    CHECK(0);
    return NULL;
}

/* All target I/O is in memory. No host filesystem or sysctl calls are made. */
static I
sc6(I n, I a, I b, I c, I d, I e, I f)
{
    if (n == SYS_open) {
        const char *path = (const char *)a;
        if (mock_off_open_error && strcmp(path, BB_OFF) == 0) return -13;
        int i = mock_find(path, (b & O_CREAT) != 0);
        if (i < 0) return -2;
        struct mock_file *file = &mock_files[i];
        if (!file->present) {
            if (!(b & O_CREAT)) return -2;
            file->present = 1;
            file->length = 0;
            file->data[0] = 0;
            mock_mutations++;
        }
        if (b & O_TRUNC) {
            file->length = 0;
            file->data[0] = 0;
            mock_mutations++;
        }
        file->flags = b;
        file->position = (b & O_APPEND) ? file->length : 0;
        return i + 3;
    }
    if (n == SYS_read || n == SYS_write || n == SYS_close) {
        CHECK(a >= 3 && a < 27);
        struct mock_file *file = &mock_files[a - 3];
        CHECK(file->path != NULL && file->present);
        if (n == SYS_close)
            return mock_state_close_error && (file->flags & O_WRONLY) &&
                strcmp(file->path, BB_STATE) == 0 ? -5 : 0;
        CHECK(c >= 0);
        if (n == SYS_read) {
            if (mock_off_read_error && strcmp(file->path, BB_OFF) == 0) return -1;
            if (mock_state_read_error && strcmp(file->path, BB_STATE) == 0) return -5;
            size_t count = file->length - file->position;
            if (count > (size_t)c) count = (size_t)c;
            if (mock_read_limit && count > mock_read_limit) count = mock_read_limit;
            memcpy((void *)b, file->data + file->position, count);
            file->position += count;
            return (I)count;
        }
        CHECK((file->flags & O_WRONLY) != 0);
        if (strcmp(file->path, BB_STATE) == 0) {
            if (mock_state_write_error) return -28;
            if (mock_write_limit && (size_t)c > mock_write_limit) c = (I)mock_write_limit;
        }
        CHECK(file->position + (size_t)c < sizeof(file->data));
        memcpy(file->data + file->position, (const void *)b, (size_t)c);
        file->position += (size_t)c;
        if (file->position > file->length) file->length = file->position;
        file->data[file->length] = 0;
        mock_writes++;
        mock_mutations++;
        return c;
    }
    if (n == SYS_unlink) {
        CHECK(strcmp((const char *)a, BB_OFF) == 0);
        mock_unlinks++;
        if (mock_unlink_error) return -1;
        int i = mock_find((const char *)a, 0);
        if (i < 0 || !mock_files[i].present) return -1;
        mock_files[i].present = 0;
        mock_mutations++;
        return 0;
    }
    if (n == SYS_sysctl) {
        const int *mib = (const int *)a;
        if (b == 2 && mib[0] == 0 && mib[1] == 3) {
            int key = 0;
            const char *name = (const char *)e;
            CHECK(f == (I)strlen(name));
            if (strcmp(name, "kern.bootsessionuuid") == 0) key = 1;
            if (strcmp(name, "kern.sweet_gpu") == 0) key = 2;
            if (strcmp(name, "kern.bootargs") == 0) key = 3;
            CHECK(key != 0);
            if (!mock_sysctl_value(key)) return -1;
            CHECK(*(I *)d >= (I)sizeof(int));
            *(int *)c = key;
            *(I *)d = sizeof(int);
            return 0;
        }
        CHECK(b == 1);
        const char *value = mock_sysctl_value(mib[0]);
        if (!value) return -1;
        size_t count = strlen(value) + 1;
        CHECK(*(I *)d >= (I)count);
        memcpy((void *)c, value, count);
        *(I *)d = (I)count;
        return 0;
    }
    if (n == SYS_select) {
        const I *tv = (const I *)e;
        CHECK(a == 0 && b == 0 && c == 0 && d == 0 && f == 0);
        CHECK(tv != NULL && tv[0] == 0 && tv[1] == 250000);
        mock_selects++;
        CHECK(mock_selects <= 80); /* Never really sleep; enforce 20s budget. */
        return 0;
    }
    if (n == SYS_getpid) return 63;
    CHECK(0);
    return -1;
}

static void
mock_begin(const char *name)
{
    mock_case = name;
    memset(mock_files, 0, sizeof(mock_files));
    mock_uuid = CUR;
    mock_gpu = "state=on level=1";
    mock_args = "sweetgpu=8 sweetarm64e=1";
    mock_unlink_error = mock_off_read_error = mock_off_open_error = 0;
    mock_read_limit = 0;
    mock_state_read_error = mock_state_write_error = mock_state_close_error = 0;
    mock_write_limit = 0;
    mock_unlinks = mock_writes = mock_mutations = mock_selects = 0;
    mock_ready_after = -1;
    g_waited_ms = -1;
    mock_put(BB_ARM, "armed\n");
    mock_put(INJECT, "library");
    mock_put(AIR, "library");
    mock_put(DRM, "library");
}

static void
mock_mode(int expected)
{
    const char *why = NULL;
    int actual = metal_mode(&why);
    if (actual != expected)
        fprintf(stderr, "[%s] expected mode=%d got=%d reason=%s\n",
                mock_case, expected, actual, why ? why : "(null)");
    CHECK(actual == expected);
    CHECK(why != NULL && *why != 0);
}

static void
mock_untouched(void)
{
    CHECK(mock_mutations == 0);
    CHECK(mock_unlinks == 0);
    CHECK(mock_writes == 0);
}

static void
mock_pass(void)
{
    printf("PASS %s\n", mock_case);
    mock_passed++;
}

static int
mock_env_count(const char **values, const char *expected)
{
    int count = 0;
    for (int i = 0; values && values[i]; i++)
        if (strcmp(values[i], expected) == 0) count++;
    return count;
}

int
main(void)
{
    int writes_after_failure;

    /* Run the original failure first so old-source checks fail on behavior,
     * rather than merely on the new automatic-marker spelling. */
    mock_begin("legacy old-boot automatic marker expires once");
    mock_put(BB_OFF, LEGACY);
    mock_put(BB_STATE, STATE_OLD);
    mock_mode(1);
    CHECK(mock_get(BB_OFF) == NULL && mock_unlinks == 1);
    mock_equal(BB_STATE, STATE_CUR);
    mock_mode(0);
    mock_equal(BB_OFF, AUTO_CUR);
    writes_after_failure = mock_writes;
    mock_mode(0);
    CHECK(mock_writes == writes_after_failure && mock_unlinks == 1);
    mock_pass();

    mock_begin("first attempt, failed same-boot attempt, then stable backoff");
    mock_mode(1);
    mock_equal(BB_STATE, STATE_CUR);
    CHECK(mock_get(BB_OFF) == NULL && mock_writes == 1);
    mock_mode(0);
    mock_equal(BB_OFF, AUTO_CUR);
    mock_equal(BB_STATE, STATE_CUR);
    writes_after_failure = mock_writes;
    mock_mode(0);
    CHECK(mock_writes == writes_after_failure && mock_unlinks == 0);
    mock_pass();

    mock_begin("healthy current-boot launch may be restarted");
    mock_put(BB_STATE, "alive=1 boot=" CUR "\n");
    mock_mode(1);
    mock_equal(BB_STATE, STATE_CUR);
    CHECK(mock_get(BB_OFF) == NULL);
    mock_pass();

    mock_begin("legacy same-boot marker stays off");
    mock_put(BB_OFF, LEGACY);
    mock_put(BB_STATE, STATE_CUR);
    mock_mode(0);
    mock_equal(BB_OFF, LEGACY);
    mock_equal(BB_STATE, STATE_CUR);
    mock_untouched();
    mock_pass();

    mock_begin("legacy UUID comparison is case insensitive");
    mock_put(BB_OFF, LEGACY);
    mock_put(BB_STATE, "alive=0 boot=" CUR_LOWER "\n");
    mock_mode(0);
    mock_equal(BB_OFF, LEGACY);
    mock_untouched();
    mock_pass();

    const char *bad_states[] = {NULL, "alive=1 boot=" OLD "\n",
        "alive=0 boot=invalid\n", "alive=0 boot=" OLD " trailing\n",
        STATE_OLD "manual override\n"};
    for (size_t i = 0; i < sizeof(bad_states) / sizeof(bad_states[0]); i++) {
        mock_begin("legacy marker needs intact failed-launch state");
        mock_put(BB_OFF, LEGACY);
        if (bad_states[i]) mock_put(BB_STATE, bad_states[i]);
        mock_mode(0);
        mock_equal(BB_OFF, LEGACY);
        if (bad_states[i]) mock_equal(BB_STATE, bad_states[i]);
        else CHECK(mock_get(BB_STATE) == NULL);
        mock_untouched();
        mock_pass();
    }

    const char *manual[] = {"", "disabled by user\n", "manual\nsecond line\n",
        "the previous Metal launch of this boot never became healthy (bgmtl-env) edited\n",
        "bgmtl-env auto-off boot=\n", "bgmtl-env auto-off boot=bad\n",
        "bgmtl-env auto-off boot=" OLD " trailing\n",
        AUTO_OLD "manual override\n", LEGACY "manual override\n"};
    for (size_t i = 0; i < sizeof(manual) / sizeof(manual[0]); i++) {
        mock_begin("manual, empty, unknown or malformed off marker is preserved");
        mock_put(BB_OFF, manual[i]);
        mock_put(BB_STATE, STATE_OLD);
        mock_mode(0);
        mock_equal(BB_OFF, manual[i]);
        mock_equal(BB_STATE, STATE_OLD);
        mock_untouched();
        mock_pass();
    }

    const char *bad_boots[] = {NULL, "", "invalid", CUR "trailing"};
    for (size_t i = 0; i < sizeof(bad_boots) / sizeof(bad_boots[0]); i++) {
        mock_begin("missing or malformed current UUID never clears off");
        mock_uuid = bad_boots[i];
        mock_put(BB_OFF, AUTO_OLD);
        mock_put(BB_STATE, STATE_OLD);
        mock_mode(0);
        mock_equal(BB_OFF, AUTO_OLD);
        mock_equal(BB_STATE, STATE_OLD);
        mock_untouched();
        mock_pass();
    }

    mock_begin("unlink failure preserves marker and state");
    mock_put(BB_OFF, AUTO_OLD);
    mock_put(BB_STATE, STATE_OLD);
    mock_unlink_error = 1;
    mock_mode(0);
    mock_equal(BB_OFF, AUTO_OLD);
    mock_equal(BB_STATE, STATE_OLD);
    CHECK(mock_unlinks == 1 && mock_mutations == 0 && mock_writes == 0);
    mock_pass();

    mock_begin("new-format old-boot marker does not require legacy state");
    mock_put(BB_OFF, AUTO_OLD);
    mock_mode(1);
    CHECK(mock_get(BB_OFF) == NULL && mock_unlinks == 1);
    mock_equal(BB_STATE, STATE_CUR);
    mock_pass();

    mock_begin("new-format same-boot marker stays off, case insensitive");
    mock_put(BB_OFF, "bgmtl-env auto-off boot=" CUR_LOWER "\n");
    mock_mode(0);
    mock_equal(BB_OFF, "bgmtl-env auto-off boot=" CUR_LOWER "\n");
    mock_untouched();
    mock_pass();

    mock_begin("expired marker cannot override current-boot failed state");
    mock_put(BB_OFF, AUTO_OLD);
    mock_put(BB_STATE, STATE_CUR);
    mock_mode(0);
    mock_equal(BB_OFF, AUTO_CUR);
    mock_equal(BB_STATE, STATE_CUR);
    CHECK(mock_unlinks == 1);
    mock_pass();

    mock_begin("unopenable off file does not grant a retry");
    mock_put(BB_OFF, AUTO_OLD);
    mock_put(BB_STATE, STATE_OLD);
    mock_off_open_error = 1;
    mock_mode(0);
    mock_equal(BB_OFF, AUTO_OLD);
    mock_untouched();
    mock_pass();

    mock_begin("embedded NUL never hides manual off contents");
    const char embedded[] = "bgmtl-env auto-off boot=" OLD "\0manual override\n";
    mock_put(BB_OFF, AUTO_OLD);
    struct mock_file *off_file = &mock_files[mock_find(BB_OFF, 0)];
    memcpy(off_file->data, embedded, sizeof(embedded));
    off_file->length = sizeof(embedded) - 1;
    mock_mode(0);
    CHECK(off_file->present);
    mock_untouched();
    mock_pass();

    mock_begin("oversized off contents are preserved");
    char oversized[300];
    memset(oversized, 'x', sizeof(oversized) - 1);
    memcpy(oversized, AUTO_OLD, sizeof(AUTO_OLD) - 1);
    oversized[sizeof(oversized) - 1] = 0;
    mock_put(BB_OFF, oversized);
    mock_mode(0);
    mock_equal(BB_OFF, oversized);
    mock_untouched();
    mock_pass();

    mock_begin("short reads still verify complete markers and current-boot state");
    mock_put(BB_OFF, AUTO_OLD);
    mock_read_limit = 7;
    mock_mode(1);
    CHECK(mock_get(BB_OFF) == NULL && mock_unlinks == 1);
    mock_equal(BB_STATE, STATE_CUR);
    mock_mode(0);
    mock_equal(BB_OFF, AUTO_CUR);
    mock_pass();

    mock_begin("CRLF automatic marker may expire across boots");
    mock_put(BB_OFF, "bgmtl-env auto-off boot=" OLD "\r\n");
    mock_mode(1);
    CHECK(mock_get(BB_OFF) == NULL && mock_unlinks == 1);
    mock_pass();

    mock_begin("unreadable off body does not grant a retry");
    mock_put(BB_OFF, AUTO_OLD);
    mock_put(BB_STATE, STATE_OLD);
    mock_off_read_error = 1;
    mock_mode(0);
    mock_equal(BB_OFF, AUTO_OLD);
    mock_untouched();
    mock_pass();

    mock_begin("not armed: no automatic marker deletion");
    mock_files[mock_find(BB_ARM, 0)].present = 0;
    mock_put(BB_OFF, AUTO_OLD);
    mock_mode(0);
    mock_equal(BB_OFF, AUTO_OLD);
    mock_untouched();
    mock_pass();

    const char *libraries[] = {INJECT, AIR, DRM};
    for (size_t i = 0; i < sizeof(libraries) / sizeof(libraries[0]); i++) {
        mock_begin("each missing library prevents an attempted launch");
        mock_files[mock_find(libraries[i], 0)].present = 0;
        mock_mode(0);
        CHECK(mock_get(BB_STATE) == NULL && mock_get(BB_OFF) == NULL);
        mock_untouched();
        mock_pass();
    }

    mock_begin("GPU off without sweetgpu=8: no wait, no attempt");
    mock_gpu = "state=off";
    mock_args = "sweetgpu=0";
    mock_mode(0);
    CHECK(mock_selects == 0 && mock_get(BB_STATE) == NULL);
    mock_untouched();
    mock_pass();

    mock_begin("GPU off with unavailable bootargs: no wait, no attempt");
    mock_gpu = "state=off";
    mock_args = NULL;
    mock_mode(0);
    CHECK(mock_selects == 0 && mock_get(BB_STATE) == NULL);
    mock_untouched();
    mock_pass();

    mock_begin("GPU readiness wait is bounded to 20 seconds");
    mock_gpu = "state=off";
    mock_mode(0);
    CHECK(mock_selects == 80 && mock_get(BB_STATE) == NULL);
    mock_untouched();
    mock_pass();

    mock_begin("GPU becomes ready during bounded wait");
    mock_gpu = "state=off";
    mock_ready_after = 2;
    mock_mode(1);
    CHECK(mock_selects == 2 && g_waited_ms == 500);
    mock_equal(BB_STATE, STATE_CUR);
    mock_pass();

    mock_begin("initializer injects BGMTL_BB only after allowed retry");
    mock_put(BB_OFF, AUTO_OLD);
    const char *input[] = {"KEEP_ME=ok", "BGMTL_BB=0", NULL};
    const char **environment = input;
    const char *argv[] = {"/usr/libexec/backboardd", NULL};
    struct ProgramVars vars = {NULL, NULL, NULL, &environment, NULL};
    bgmtl_env(1, argv, input, NULL, &vars);
    CHECK(mock_env_count(environment, "KEEP_ME=ok") == 1);
    CHECK(mock_env_count(environment, "BGMTL_BB=1") == 1);
    CHECK(mock_env_count(environment, "BGMTL_BB=0") == 0);
    CHECK(mock_get(ENVLOG) && strstr(mock_get(ENVLOG), ": BGMTL_BB=1 (Metal)"));
    mock_pass();

    mock_begin("initializer preserves manual disable and caller environment");
    mock_put(BB_OFF, "manual disable\n");
    const char *manual_input[] = {"KEEP_ME=ok", NULL};
    environment = manual_input;
    vars.environPtr = &environment;
    bgmtl_env(1, argv, manual_input, NULL, &vars);
    CHECK(environment == manual_input);
    CHECK(mock_env_count(environment, "BGMTL_BB=1") == 0);
    mock_equal(BB_OFF, "manual disable\n");
    CHECK(mock_unlinks == 0 && mock_get(BB_STATE) == NULL);
    CHECK(mock_get(ENVLOG) && strstr(mock_get(ENVLOG), ": stock (bgmtl-bb.off present)"));
    mock_pass();

    mock_begin("observed Raphael legacy marker permits exactly one new attempt");
    mock_uuid = CUR_LOWER;
    mock_put(BB_OFF, LEGACY);
    mock_put(BB_STATE, STATE_OLD);
    mock_mode(1);
    mock_mode(0);
    mock_equal(BB_OFF, "bgmtl-env auto-off boot=" CUR_LOWER "\n");
    mock_pass();

    mock_begin("missing session identity cannot grant untracked attempts");
    mock_uuid = NULL;
    mock_mode(0);
    mock_untouched();
    mock_pass();

    mock_begin("cannot replace unreadable current failure state");
    mock_put(BB_STATE, STATE_CUR);
    mock_state_read_error = 1;
    mock_mode(0);
    mock_untouched();
    mock_pass();

    mock_begin("truncated prior state does not grant a retry");
    mock_put(BB_STATE, "alive=0 boot=AAAAA");
    mock_mode(0);
    mock_untouched();
    mock_pass();

    mock_begin("full state volume cannot grant a compositor attempt");
    mock_state_write_error = 1;
    mock_mode(0);
    mock_mode(0);
    mock_pass();

    mock_begin("state close failure does not grant a compositor attempt");
    mock_state_close_error = 1;
    mock_mode(0);
    mock_pass();

    mock_begin("short state writes must finish before enabling the compositor");
    mock_write_limit = 3;
    mock_mode(1);
    mock_equal(BB_STATE, STATE_CUR);
    mock_mode(0);
    mock_equal(BB_OFF, AUTO_CUR);
    mock_pass();

    printf("bgmtl-env: %d host regression cases passed\n", mock_passed);
    return 0;
}
