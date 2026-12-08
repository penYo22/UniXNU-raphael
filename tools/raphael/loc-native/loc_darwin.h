/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef LOC_DARWIN_H
#define LOC_DARWIN_H
#include "loc_native.h"
struct ln_darwin {
    int lock_fd;
    uint32_t timebase_numer, timebase_denom;
};
/* Opens the fixed root-owned /var/run/sweet-loc.lock cooperatively used by
 * loc-bridge.py. Keep context/backend alive and do not copy or share them.
 * Every other caller must honor this lock; arbitrary root sysctl writers can
 * still race the integer control ABI. No Mach or socket service is created.
 * This is a per-call session backend, not a daemon, Apple adapter or provider.
 * Returns ENOTSUP on non-Apple hosts; host stubs are not Darwin validation. */
int ln_darwin_open(struct ln_darwin *context, struct ln_backend *backend);
int ln_darwin_close(struct ln_darwin *context, struct ln_backend *backend);
#endif
