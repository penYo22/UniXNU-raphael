/* Host shims for the real cpufreq worker and touch hook, not a model of XNU scheduling. */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef __unused
#define __unused __attribute__((unused))
#endif
#define NSEC_PER_MSEC 1000000ull
#define NSEC_PER_SEC 1000000000ull
#define MIN(a,b) ((a) < (b) ? (a) : (b))
#define THREAD_CONTINUE_NULL NULL
typedef uintptr_t vm_offset_t;
typedef int thread_t, wait_result_t;
typedef void (*thread_continue_t)(void *, wait_result_t);
enum { KERN_SUCCESS };
typedef struct {
    unsigned num_cpus;
    struct { int cpu_id; unsigned phys_id; } cpus[8];
} ml_topology_info_t;
#include "sweet-cpu-state.inc"

static ml_topology_info_t topo;
static bool raphael, beryllium;
static unsigned online, starts, sleeps, touches, enabled;
static int amp_arg, pri_arg;
static uint64_t now;
static const ml_topology_info_t *ml_get_topology_info(void) { return &topo; }
static bool sweet_board_raphael(void) { return raphael; }
static bool sweet_board_beryllium(void) { return beryllium; }
static bool sweet_cpu_signal_is_enabled(unsigned i) { return online & (1u << i); }
static void cf_sleep_ms(unsigned ms) { assert(ms == 100 && ++sleeps < CPUFREQ_UP_WAIT_S * 10); }
static void sweet_amp_enable(uint64_t big, uint64_t little, int pri) {
    assert(big == 0xf0 && little == 0x0f && pri == cf_amp_pri && online == 255);
    ++enabled;
}
static void sweet_gpu_input_boost(uint64_t when) { assert(now == when); ++touches; }
static uint64_t mach_absolute_time(void) { return now; }
static void nanoseconds_to_absolutetime(uint64_t n, uint64_t *t) { *t = n; }
static int kernel_thread_start(thread_continue_t fn, void *arg, thread_t *thread) {
    *thread = 1;
    ++starts;
    fn(arg, 0);
    return KERN_SUCCESS;
}
static void thread_deallocate(thread_t t) { assert(t == 1); }
static thread_t current_thread(void) { return 1; }
static void thread_terminate(thread_t t) { assert(t == 1); }
static void thread_block(void *cont) { assert(!cont); }
static bool PE_parse_boot_argn(const char *key, void *dst, size_t size) {
    if (!strcmp(key, "sweetcpufreq")) {
        assert(beryllium && size >= 4);
        memcpy(dst, "off", 4);
        return true;
    }
    assert(size == sizeof(int));
    if (!strcmp(key, "sweetamp") && amp_arg >= 0) *(int *)dst = amp_arg;
    else if (!strcmp(key, "sweetamp_prio") && pri_arg >= 0) *(int *)dst = pri_arg;
    else return false;
    return true;
}

/* None of the SDM845 frequency or accounting paths may run. */
#define cf_setup(...) abort()
#define cf_cluster_load(...) (abort(), 0)
#define cf_request(...) abort()
#define cf_rd(...) (abort(), 0u)
#define cf_log_summary(...) abort()
#define cf_gov_step(...) abort()
#define absolutetime_to_nanoseconds(a, b) (*(b) = (a))
static void quiet(const char *fmt __unused, ...) {}
#define printf quiet
#include "sweet-cpu.inc"

int main(void) {
    for (unsigned i = 0; i < 12; ++i) {
        raphael = i < 10;
        beryllium = i == 10;
        online = 255;
        starts = sleeps = enabled = touches = 0;
        cf_started = cf_amp_on = false;
        cf_amp_big = cf_in_last = cf_in_hold_abs = 0;
        cf_amp = 1; cf_amp_pri = 31;
        amp_arg = pri_arg = -1;
        topo.num_cpus = 8;
        for (int c = 0; c < 8; ++c) {
            topo.cpus[c].cpu_id = c;
            topo.cpus[c].phys_id = (unsigned)c << 8;
        }
        switch (i) {
        case 1: amp_arg = 0; break;
        case 2: topo.num_cpus = 4; break;
        case 3: topo.cpus[4].phys_id = 0x300; break;
        case 4: topo.cpus[7].cpu_id = 64; break;
        case 5: online = 127; break;
        case 6: pri_arg = 37; break;
        case 7: pri_arg = 128; break;
        case 8: topo.num_cpus = 9; break;
        case 9: topo.cpus[3].cpu_id = 0; break;
        }
        sweet_cpufreq_max();
        sweet_cpufreq_max();
        const bool steer = i == 0 || i == 6 || i == 7 || i == 10;
        assert(enabled == (unsigned)steer && cf_amp_on == steer);
        assert(cf_amp_big == (steer ? 0xf0u : 0u) && cf_amp_pri == (i == 6 ? 37 : 31));
        assert(starts == (unsigned)(i != 1 && i != 11));
        assert(sleeps == (i == 5 ? CPUFREQ_UP_WAIT_S * 10 - 1u : 0u));
        assert(cf_mode == MODE_OFF && (!raphael || !cf_in_khz));
        now = 100 * NSEC_PER_MSEC;
        sweet_input_boost();
        sweet_input_boost();
        now += 10 * NSEC_PER_MSEC;
        sweet_input_boost();
        assert(touches == (i == 11 ? 0u : 2u));
    }
    puts("PASS idle steering: topology, offline timeout, priority, rollback, GPU touch, no CPU MMIO");
}
