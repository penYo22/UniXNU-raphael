/* SPDX-License-Identifier: BSD-2-Clause */
#include "loc_darwin.h"
#include <errno.h>
#include <string.h>
#ifdef __APPLE__
#include <fcntl.h>
#include <mach/mach_time.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <time.h>
#include <unistd.h>

static int raw_read(const char *name, void *data, size_t capacity, size_t *length) {
    if (!data || !length || !capacity) return EINVAL;
    *length = 0;
    size_t n = capacity;
    if (sysctlbyname(name, data, &n, NULL, 0) == -1) return errno;
    if (n > capacity) return EOVERFLOW;
    *length = n;
    return 0;
}
static int status_read(void *context, void *data, size_t capacity, size_t *length) {
    (void)context;
    return raw_read("kern.sweet_loc_status", data, capacity, length);
}
static int snapshot_read(void *context, void *data, size_t capacity, size_t *length) {
    (void)context;
    return raw_read("kern.sweet_loc_packets", data, capacity, length);
}
static int control_write(void *context, unsigned seconds) {
    (void)context;
    if (seconds > 300) return EINVAL;
    int value = (int)seconds;
    return sysctlbyname("kern.sweet_loc_control", NULL, NULL, &value, sizeof(value)) == -1 ? errno : 0;
}
static uint64_t absolute_ms(void *opaque) {
    const struct ln_darwin *context = opaque;
    __uint128_t ns = (__uint128_t)mach_absolute_time() * context->timebase_numer / context->timebase_denom;
    return (uint64_t)(ns / 1000000u);
}
static int wait_ms(void *context, unsigned milliseconds) {
    (void)context;
    struct timespec requested = { (time_t)(milliseconds / 1000), (long)(milliseconds % 1000) * 1000000L };
    while (nanosleep(&requested, &requested) == -1) if (errno != EINTR) return errno;
    return 0;
}
int ln_darwin_open(struct ln_darwin *context, struct ln_backend *backend) {
    if (!context || !backend) return EINVAL;
    memset(context, 0, sizeof(*context)); context->lock_fd = -1;
    memset(backend, 0, sizeof(*backend));
    if (geteuid() != 0) return EPERM;
    int fd = open("/var/run/sweet-loc.lock", O_CREAT | O_RDWR | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd == -1) return errno;
    struct stat info;
    int e = 0;
    if (fstat(fd, &info) == -1) e = errno;
    else if (!S_ISREG(info.st_mode) || info.st_uid != 0 || info.st_nlink != 1 || (info.st_mode & 077)) e = EPERM;
    else if (flock(fd, LOCK_EX | LOCK_NB) == -1) e = errno;
    mach_timebase_info_data_t tb = {0};
    if (!e && (mach_timebase_info(&tb) != 0 || !tb.numer || !tb.denom)) e = EIO;
    if (e) { close(fd); return e; }
    context->lock_fd = fd; context->timebase_numer = tb.numer; context->timebase_denom = tb.denom;
    backend->context = context; backend->read_status = status_read; backend->read_snapshot = snapshot_read;
    backend->control = control_write; backend->now_ms = absolute_ms; backend->sleep_ms = wait_ms;
    backend->exclusive_owner = true;
    return 0;
}
int ln_darwin_close(struct ln_darwin *context, struct ln_backend *backend) {
    if (!context || !backend) return EINVAL;
    int e = context->lock_fd >= 0 && close(context->lock_fd) == -1 ? errno : 0;
    memset(backend, 0, sizeof(*backend));
    memset(context, 0, sizeof(*context)); context->lock_fd = -1;
    return e;
}
#else
int ln_darwin_open(struct ln_darwin *context, struct ln_backend *backend) {
    if (!context || !backend) return EINVAL;
    memset(context, 0, sizeof(*context)); context->lock_fd = -1;
    memset(backend, 0, sizeof(*backend));
    return ENOTSUP;
}
int ln_darwin_close(struct ln_darwin *context, struct ln_backend *backend) {
    if (!context || !backend) return EINVAL;
    memset(context, 0, sizeof(*context)); context->lock_fd = -1;
    memset(backend, 0, sizeof(*backend));
    return 0;
}
#endif
