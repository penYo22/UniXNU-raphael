// Offline IOKit and GPU shims for the replayed Sweet user client (test-official-gpu.py).
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <vector>
#include "NativeAdrenoHandleIndex.h"
#include "native_adreno_abi_v2.h"
#define _Static_assert static_assert
#include "SweetAdrenoABI.h"

using IOReturn = int;
using UInt32 = uint32_t;
using IOOptionBits = unsigned;
using task_t = int;
using IOByteCount = uint64_t;
using addr64_t = uint64_t;
using vm_size_t = size_t;
enum { kIOReturnSuccess, kIOReturnBadArgument, kIOReturnNoResources, kIOReturnNoMemory,
       kIOReturnNotReady, kIOReturnNoSpace, kIOReturnBusy, kIOReturnNotPermitted, kIOReturnUnsupported,
       kIOReturnTimeout, kIOReturnIOError };
enum { kernel_task, kIODirectionInOut, kIOMemoryKernelUserShared, kIOMapWriteCombineCache, kIOMemoryMapperNone };
constexpr uint64_t PAGE_SIZE = 16384, NSEC_PER_MSEC = 1000000, gScratchPA = 0;
static uint64_t round_page_64(uint64_t n) { return (n + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1); }
#ifndef __unused
#define __unused __attribute__((unused))
#endif
#define APPLE_KEXT_OVERRIDE
#define OSDeclareDefaultStructors(T)
#define OSSafeReleaseNULL(p) do { if (p) (p)->release(); (p) = nullptr; } while (0)
#define IOFreeData(p, n) std::free(p)
#define IOMallocZeroData(n) test_alloc(n)
static void IOLog(const char *, ...) {}
struct OSObject {};
struct IOExternalMethodDispatch {};
struct IOExternalMethodArguments {
    const void *structureInput;
    size_t structureInputSize;
    void *structureOutput;
    size_t structureOutputSize;
    void *structureInputDescriptor = nullptr, *structureOutputDescriptor = nullptr;
    unsigned scalarInputCount = 0, scalarOutputCount = 0;
};
struct IOUserClient {
    bool initWithTask(task_t, void *, UInt32) { return true; }
    void free() {}
    void terminate() {}
};
struct IOLock { bool held = false; } gpuLock, pidLock;
static void IOLockLock(IOLock *p) { assert(!p->held); p->held = true; }
static void IOLockUnlock(IOLock *p) { assert(p->held); p->held = false; }
static void sweet_gpu_lock() { IOLockLock(&gpuLock); }
static void sweet_gpu_unlock() { IOLockUnlock(&gpuLock); }
static int proc_selfpid() { return 42; }
struct SweetSurface { void retain() { std::abort(); } void release() { std::abort(); } };
struct IOMemoryMap { void unmap() { std::abort(); } void release() { std::abort(); } };
static unsigned live;
struct IOMemoryDescriptor {
    std::vector<uint8_t> storage;
    unsigned refs = 1;
    static IOMemoryDescriptor *inTaskWithOptions(task_t, unsigned, size_t n, size_t) {
        assert(!gpuLock.held && n % PAGE_SIZE == 0);
        if (test_fail_alloc) return nullptr;
        ++live;
        return new IOMemoryDescriptor{std::vector<uint8_t>(n)};
    }
    void *getBytesNoCopy() { return storage.data(); }
    addr64_t getPhysicalSegment(uint64_t offset, IOByteCount *length, unsigned) {
        assert(offset < storage.size());
        *length = storage.size() - offset;
        return PAGE_SIZE + offset;
    }
    void retain() { assert(refs && gpuLock.held); ++refs; }
    void release() { assert(refs); if (!--refs) { --live; delete this; } }
};
using IOBufferMemoryDescriptor = IOMemoryDescriptor;
#include "sweet-ring.inc"
using vm_offset_t = uintptr_t;
static uint32_t cpWords[(SCRATCH_OFF + SCRATCH_SIZE) / 4];
static vm_offset_t cp_memory = reinterpret_cast<uintptr_t>(cpWords);
static uint32_t &completed = cpWords[(SCRATCH_OFF + SCRATCH_FENCE) / 4];
static uint32_t &issued = a630_dev.seqno;
static unsigned ring_wptr = RING_SIZE / 4 - 7, hwWptr = ring_wptr, epoch;
static bool ringFull, fault, recover = true, gxOn = true, a630_awake = true, a630_stamps;
static uint64_t a630_last_active, now;
static struct { bool a640; uint32_t chipid; } board{true, 0x06040001}, *gb = &board;
static struct { unsigned mhz; } gpu_levels[] = {{710}};
static uint32_t a630_level_max, a630_suspends;
enum { gmu, GMU_AO_COUNTER_H, GMU_AO_COUNTER_L, GMU_AO_AHB_FENCE_CTRL, GMU_AHB_FENCE_STATUS,
       GMU_RPMH_POWER_STATE, cc, GPUCC_GX_GDSCR, smmu_base, CP_CB, SMMU_CB_FSR,
       A6XX_CP_RB_RPTR, A6XX_CP_RB_WPTR, A6XX_CP_ALWAYS_ON_COUNTER, SMMU_CB_FAR, SMMU_CB_FSYNR0 };
static unsigned SMMU_CB(unsigned id) { return id; }
static uint64_t timer;
static uint32_t gpu_rd(unsigned base, unsigned reg) {
    assert(gpuLock.held && !a630_dev.lost);
    if (base == cc && reg == GPUCC_GX_GDSCR) return gxOn;
    if (base == smmu_base + CP_CB) {
        if (reg == SMMU_CB_FSR) return fault ? 2 : 0;
        assert(fault && (reg == SMMU_CB_FAR || reg == SMMU_CB_FAR + 4 || reg == SMMU_CB_FSYNR0));
        return 0;
    }
    assert(base == gmu);
    if (reg == GMU_AO_AHB_FENCE_CTRL || reg == GMU_AHB_FENCE_STATUS || reg == GMU_RPMH_POWER_STATE) return 0;
    assert(reg == GMU_AO_COUNTER_H || reg == GMU_AO_COUNTER_L);
    const uint64_t ticks = timer++;
    return reg == GMU_AO_COUNTER_H ? uint32_t(ticks >> 32) : uint32_t(ticks);
}
static std::function<void()> onWait;
static std::vector<uint32_t> published;
static void gpu_wr(unsigned base, unsigned reg, unsigned value) {
    assert(gpuLock.held && fault && base == smmu_base + CP_CB && reg == SMMU_CB_FSR && value == 2);
    fault = false;
}
static bool gx_is_on(unsigned v) { return v != 0; }
static bool gpu_resume() { std::abort(); }
static void delay(unsigned us) { assert(gpuLock.held); now += us * 1000ull; }
static unsigned gpu_r(unsigned reg) {
    assert(gpuLock.held && (reg == A6XX_CP_RB_WPTR || reg == A6XX_CP_RB_RPTR));
    return reg == A6XX_CP_RB_RPTR && ringFull ? (hwWptr + 1) % (RING_SIZE / 4) : hwWptr;
}
static void gpu_w(unsigned reg, unsigned value) {
    assert(gpuLock.held && reg == A6XX_CP_RB_WPTR && value < RING_SIZE / 4 && !ringFull);
    published.clear();
    while (hwWptr != value) {
        published.push_back(cpWords[RING_OFF / 4 + hwWptr]);
        hwWptr = (hwWptr + 1) % (RING_SIZE / 4);
    }
}
constexpr uint64_t NSEC_PER_SEC = 1000000000, NSEC_PER_USEC = 1000;
static uint64_t mach_absolute_time() { return now; }
static void nanoseconds_to_absolutetime(uint64_t n, uint64_t *out) { *out = n; }
static void delay_for_interval(unsigned n, uint64_t unit) {
    assert(!gpuLock.held);
    now += n * unit;
    if (onWait) { auto fn = std::move(onWait); onWait = {}; fn(); }
}
static void IOSleep(unsigned ms) { delay_for_interval(ms, NSEC_PER_MSEC); }
static bool sweet_gpu_recover(const char *) {
    if (!recover) return false;
    ++epoch;
    completed = issued;
    return true;
}
static void sweet_gpu_report(const char *) { assert(gpuLock.held); }
static uint32_t sweet_gpu_epoch() { assert(gpuLock.held); return epoch; }
static void sweet_gpu_debug(uint32_t *) { std::abort(); }
static void sweet_gpu_cache_sync(void *, size_t) {}
static void sweet_gpu_vm_flush() { assert(gpuLock.held); }
static std::map<uint64_t, bool> pages;
static uint64_t failAt;
static bool sweet_gpu_vm_map(uint64_t va, uint64_t, bool ro) {
    assert(gpuLock.held);
    if (va == failAt) return false;
    assert(pages.emplace(va, ro).second);
    return true;
}
static void sweet_gpu_vm_unmap(uint64_t va, uint64_t n) {
    assert(gpuLock.held);
    for (uint64_t off = 0; off < n; off += 4096) pages.erase(va + off);
}

// Permit the initial submit traces, but no lost ranges or invalid IB diagnostics.
static void trace(const char *format, ...) {
    assert(std::strstr(format, "SWEET GPU: submit %u:") || (fault && std::strstr(format, "SMMU CB%u FAULT")));
}
#define printf trace
#include "sweet-bo.inc"
#undef printf

IOReturn SweetAdrenoUserClient::cpuPrep(sweet_msm_gem_cpu_prep *) { std::abort(); }
IOReturn SweetAdrenoUserClient::submit(sweet_msm_gem_submit *) { std::abort(); }
IOReturn SweetAdrenoUserClient::waitFenceCall(sweet_msm_wait_fence *) { std::abort(); }
IOReturn SweetAdrenoUserClient::surfaceBo(sweet_gpu_surface_bo *) { std::abort(); }
IOReturn SweetAdrenoUserClient::boSync(sweet_gpu_bo_sync *) { std::abort(); }

int main() {
    static_assert(sizeof(SweetAdrenoUserClient) <= 16384, "user client grew beyond one page");
    a630_dev.ready = true;
    issued = completed = 100;
    gClientsLock = &pidLock;
    gvm_free[0] = {GVM_BASE, GVM_END - GVM_BASE};
    gvm_nfree = 1;
    test_fail_alloc = true;
    SweetAdrenoUserClient failed{};
    assert(!failed.initWithTask(1, nullptr, 0) && !gClientPids[0].count);
    failed.free();
    test_fail_alloc = false;
    SweetAdrenoUserClient client{};
    assert(client.initWithTask(1, nullptr, 0));
    auto *connection = &client;
    auto call = [&](uint32_t sel, const void *in, size_t n, void *out, size_t cap) {
        IOExternalMethodArguments args{in, n, out, cap};
        auto ret = connection->externalMethod(sel, &args, nullptr, nullptr, nullptr);
        assert(!gpuLock.held && !pidLock.held);
        return ret;
    };
    constexpr uint32_t magic = 0x4e544e4c;
    struct Header { uint32_t magic, method; } hdr{magic, UINT32_MAX};
    assert(!call(0, &hdr, 8, nullptr, 0));
    assert(call(0, &hdr, 4, nullptr, 0) == kIOReturnBadArgument);
    hdr.method = NativeAdrenoMethodGetDeviceInfo;
    NativeAdrenoAbiDeviceInfo info{};
    assert(!call(1, &hdr, 8, &info, sizeof(info)) && info.chip_id == 0x06040001);
    assert(info.uche_trap_base == 0x0001fffffffff000ull);
    Header statusHdr{magic, NativeAdrenoMethodGetStatus}, clockHdr{magic, NativeAdrenoMethodGetTimestamp};
    NativeAdrenoAbiStatus status{};
    NativeAdrenoAbiTimestamp stamp{};
    assert(call(0, &statusHdr, 8, &status, 8) == kIOReturnBadArgument);
    assert(call(0, &clockHdr, 8, nullptr, 8) == kIOReturnBadArgument);
    timer = 0x1fffffffeull;
    assert(!call(0, &clockHdr, 8, &stamp, 8) && stamp.ticks == 0x200000001ull);
    a630_suspends = 13;
    assert(!call(0, &statusHdr, 8, &status, 16) && !status.faults && status.suspends == 13);
    struct QueueCall { Header h; NativeAdrenoAbiQueue req; } open{{magic, NativeAdrenoMethodCreateQueue}, {0}};
    NativeAdrenoAbiQueueReply q{};
    auto openQueue = [&]() { return call(0, &open, sizeof(open), &q, sizeof(q)); };
    auto closeQueue = [&](uint64_t id) {
        QueueCall msg{{magic, NativeAdrenoMethodCloseQueue}, {id}};
        return call(0, &msg, sizeof(msg), nullptr, 0);
    };
    open.req.queue = 1;
    assert(openQueue() == kIOReturnBadArgument);
    open.req.queue = 0;
    assert(call(0, &open, 8, &q, 8) == kIOReturnBadArgument);
    assert(call(0, &open, sizeof(open), &q, 4) == kIOReturnBadArgument);
    assert(closeQueue(0) == kIOReturnBadArgument && closeQueue(UINT64_MAX) == kIOReturnBadArgument);
    sweet_msm_submitqueue old{};
    assert(!call(SWEET_GPU_SEL_SUBMITQUEUE_NEW, &old, sizeof(old), &old, sizeof(old)));
    assert(!openQueue() && q.queue && q.queue != old.id);
    const uint32_t firstQueue = uint32_t(q.queue);
    assert(call(SWEET_GPU_SEL_SUBMITQUEUE_CLOSE, &firstQueue, 4, nullptr, 0) == kIOReturnBadArgument);
    assert(closeQueue(old.id) == kIOReturnBadArgument);
    assert(!call(SWEET_GPU_SEL_SUBMITQUEUE_CLOSE, &old.id, 4, nullptr, 0));
    for (unsigned i = 2; i < QUEUE_IDS; ++i) assert(!openQueue() && q.queue != firstQueue);
    assert(openQueue() == kIOReturnNoResources);
    assert(!closeQueue(firstQueue) && closeQueue(firstQueue) == kIOReturnBadArgument);
    a630_dev.lost = true;
    a630_dev.hangs++;
    assert(!call(0, &statusHdr, 8, &status, 16) && status.faults == 1 && status.suspends == 13);
    assert(call(0, &clockHdr, 8, &stamp, 8) == kIOReturnNotReady);
    assert(openQueue() == kIOReturnNotReady && !closeQueue(q.queue));
    a630_dev.lost = false;
    assert(!openQueue() && q.queue == firstQueue);
    struct { Header h; NativeAdrenoAbiBoAlloc req; } alloc{{magic, NativeAdrenoMethodBoAlloc}, {4096, 12, 0}};
    auto create = [&](uint64_t &h) { return call(0, &alloc, sizeof(alloc), &h, sizeof(h)); };
    auto drop = [&](uint64_t h) {
        struct { Header h; NativeAdrenoAbiBoFree req; } msg{{magic, NativeAdrenoMethodBoFree}, {h}};
        return call(0, &msg, sizeof(msg), nullptr, 0);
    };
    auto beginCpu = [&](uint64_t h, NativeAdrenoAbiBoCpuMapReply &reply, size_t cap = 16) {
        struct { Header h; NativeAdrenoAbiBoCpuMap req; } msg{{magic, NativeAdrenoMethodBoCpuMap}, {h}};
        return call(0, &msg, sizeof(msg), &reply, cap);
    };
    auto endCpu = [&](uint64_t h, uint32_t token, uint32_t reserved = 0) {
        struct { Header h; NativeAdrenoAbiBoCpuUnmap req; } msg{{magic, NativeAdrenoMethodBoCpuUnmap}, {h, token, reserved}};
        return call(0, &msg, sizeof(msg), nullptr, 0);
    };
    auto view = [&](uint32_t token, IOReturn expected = kIOReturnSuccess) {
        IOOptionBits options = ~0u;
        IOMemoryDescriptor *md = nullptr;
        assert(connection->clientMemoryForType(token, &options, &md) == expected && !gpuLock.held);
        assert(expected ? !md : (md && md->refs >= 2 && options == 0));
        return md;
    };
    auto map = [&](uint64_t h, uint64_t va, unsigned permissions) {
        struct { Header h; NativeAdrenoAbiBoMap req; } msg{{magic, NativeAdrenoMethodBoMap}, {h, va, permissions, 0, 2, 0}};
        NativeAdrenoAbiBoMapReply out{};
        auto ret = call(0, &msg, sizeof(msg), &out, sizeof(out));
        assert(out.iova == (ret ? 0 : va));
        return ret;
    };
    uint64_t first = 0, second = 0;
    assert(call(0, &alloc, sizeof(alloc), &first, 4) == kIOReturnBadArgument);
    assert(call(0, &alloc, sizeof(alloc) - 1, &first, 8) == kIOReturnBadArgument);
    test_fail_alloc = true;
    assert(create(first) == kIOReturnNoMemory && !first && !live);
    test_fail_alloc = false;
    assert(!create(first) && !create(second) && first != second && first > UINT32_MAX && pages.empty());
    NativeAdrenoAbiBoCpuMapReply cpu{}, again{};
    assert(beginCpu(1, cpu) == kIOReturnBadArgument && beginCpu(first, cpu, 8) == kIOReturnBadArgument);
    test_fail_alloc = true;
    assert(beginCpu(first, cpu) == kIOReturnNoMemory && !cpu.token);
    test_fail_alloc = false;
    assert(!beginCpu(first, cpu) && cpu.token > GEM_MAX && !cpu.reserved && cpu.bytes == 4096);
    assert(!beginCpu(first, again) && again.token == cpu.token && pages.empty());
    view(1, kIOReturnBadArgument);
    view(NativeAdrenoStatusPageType, kIOReturnBadArgument);
    auto *held = view(cpu.token);
    assert(held->storage.size() == PAGE_SIZE && held->storage[0] == 0);
    held->storage[0] = 42;
    assert(endCpu(first, cpu.token, 1) == kIOReturnBadArgument);
    assert(endCpu(second, cpu.token) == kIOReturnBadArgument && drop(first) == kIOReturnBusy);
    assert(!endCpu(first, cpu.token) && drop(first) == kIOReturnBusy);
    auto *same = view(cpu.token);
    assert(same == held && same->storage[0] == 42);
    same->release();
    assert(!endCpu(first, cpu.token) && endCpu(first, cpu.token) == kIOReturnBusy);
    view(cpu.token, kIOReturnBadArgument);
    sweet_gem_close close{1, 0};
    assert(call(SWEET_GPU_SEL_GEM_CLOSE, &close, sizeof(close), nullptr, 0) == kIOReturnBadArgument);
    assert(map(first, 0, 1) == kIOReturnBadArgument && map(first, GVM_BASE, 5) == kIOReturnBadArgument);
    assert(map(first, UINT64_MAX - 4095, 1) != 0 && pages.empty());
    assert(!map(first, GVM_BASE, 1) && pages.size() == 1 && pages.at(GVM_BASE));
    assert(!beginCpu(first, again) && again.token != cpu.token);
    assert(endCpu(first, cpu.token) == kIOReturnBadArgument && !endCpu(first, again.token));
    assert(map(first, GVM_BASE + 4096, 3) == kIOReturnBusy);
    assert(map(second, GVM_BASE, 3) == kIOReturnNoSpace);
    assert(!map(second, GVM_BASE + 4096, 3) && !pages.at(GVM_BASE + 4096));
    assert(!drop(first) && drop(first) == kIOReturnBadArgument && !drop(second) && pages.empty());
    assert(live == 1 && held->storage[0] == 42);
    held->release();

    // Force slot reuse, then fail the second PTE and retry at the top of the aperture.
    uint64_t next;
    for (unsigned i = 2; i < GEM_MAX; ++i) assert(!create(next) && !drop(next));
    alloc.req.bytes = 8192;
    assert(!create(next) && next != first && drop(first) == kIOReturnBadArgument);
    assert(!beginCpu(next, again) && again.token != cpu.token && again.bytes == 8192);
    assert(beginCpu(first, cpu) == kIOReturnBadArgument);
    view(cpu.token, kIOReturnBadArgument);
    failAt = GVM_END - 4096;
    assert(map(next, GVM_END - 8192, 3) == kIOReturnNoMemory && pages.empty());
    failAt = 0;
    assert(!map(next, GVM_END - 8192, 3));
    sweet_msm_gem_new legacy{4096, 0, 0};
    assert(!call(SWEET_GPU_SEL_GEM_NEW, &legacy, sizeof(legacy), &legacy, sizeof(legacy)));
    assert(legacy.handle && pages.size() == 6);
    assert(beginCpu(legacy.handle, cpu) == kIOReturnBadArgument);
    view(legacy.handle)->release();
    close.handle = legacy.handle;
    assert(!endCpu(next, again.token));
    struct { Header h; NativeAdrenoAbiSubmit req; } job{{magic, NativeAdrenoMethodSubmit}, {}};
    NativeAdrenoAbiSubmitReply ticket{};
    auto submitJob = [&]() { return call(0, &job, sizeof(job), &ticket, sizeof(ticket)); };
    auto wait = [&](uint64_t seq, uint64_t ns = 0) {
        struct { Header h; NativeAdrenoAbiWaitFence req; } msg{{magic, NativeAdrenoMethodWaitFence}, {seq, ns}};
        return call(0, &msg, sizeof(msg), nullptr, 0);
    };
    assert(wait(0) == kIOReturnBadArgument && wait(issued) == kIOReturnBadArgument);
    assert(submitJob() == kIOReturnBadArgument);
    job.req.buffer_count = 2;
    job.req.queue = firstQueue;
    job.req.buffers[0] = {next, GVM_END - 8192, 16};
    job.req.buffers[1] = {next, GVM_END - 4, 8};
    assert(submitJob() == kIOReturnBadArgument && published.empty());
    job.req.buffers[1] = {next, UINT64_MAX - 3, 8};
    assert(submitJob() == kIOReturnBadArgument && published.empty());
    job.req.buffers[1] = {first, GVM_END - 8064, 8};
    assert(submitJob() == kIOReturnBadArgument && published.empty());
    job.req.buffers[1].handle = next;
    job.req.reserved = NativeAdrenoSubmitScopedImports | 1;
    assert(submitJob() == kIOReturnUnsupported && published.empty());
    job.req.reserved = 0;
    // A legacy mapping could be moved or released during a Native submission.
    assert(submitJob() == kIOReturnBusy && published.empty());
    assert(!call(SWEET_GPU_SEL_GEM_CLOSE, &close, sizeof(close), nullptr, 0));
    gxOn = false;
    assert(submitJob() == kIOReturnNoResources && !ticket.fence && published.empty());
    gxOn = true;
    ringFull = true;
    assert(submitJob() == kIOReturnIOError && !ticket.fence && published.empty());
    assert(issued == 100 && epoch == 1 && !a630_dev.lost && a630_dev.hangs == 2);
    ringFull = false;
    assert(!submitJob() && ticket.fence == issued);
    // PM4 type-7 packets as observed at WPTR, including an IB straddling the physical ring end.
    const std::vector<uint32_t> expected = {
        0x70460001, 24, 0x70460001, 25,
        0x70bf8003, 0xffffe000, 0, 4, 0x70bf8003, 0xffffe080, 0, 2,
        0x70460004, 0x80000004, 0x40030200, 0, issued
    };
    assert(published == expected && hwWptr == 10);
    assert(wait(issued) == kIOReturnTimeout && wait(issued + (1ull << 32)) == kIOReturnBadArgument);
    legacy = {4096, 0, 0};
    assert(call(SWEET_GPU_SEL_GEM_NEW, &legacy, sizeof(legacy), &legacy, sizeof(legacy)) == kIOReturnBusy);
    assert(!legacy.handle && pages.size() == 2 && live == 1);
    assert(closeQueue(firstQueue) == kIOReturnBusy && drop(next) == kIOReturnBusy);
    job.req.wait_fence = issued;
    assert(submitJob() == kIOReturnTimeout && issued == ticket.fence);
    onWait = [] { completed = issued; ++epoch; };
    assert(wait(issued, 1000000) == kIOReturnIOError && wait(issued) == kIOReturnIOError);
    assert(!closeQueue(firstQueue));
    job.req.wait_fence = 0;
    assert(submitJob() == kIOReturnBadArgument);
    job.req.queue = 0;
    assert(!submitJob());
    assert(!openQueue() && q.queue == firstQueue);
    job.req.queue = firstQueue;
    job.req.wait_fence = issued;
    job.req.wait_timeout_ns = 1000000;
    onWait = [&] {
        assert(!closeQueue(firstQueue) && !openQueue() && q.queue == firstQueue);
        completed = issued;
    };
    assert(submitJob() == kIOReturnBadArgument && issued == completed);
    assert(!submitJob());
    onWait = [] { completed = issued; };
    assert(!wait(issued, 1000000) && !closeQueue(firstQueue));
    job.req.queue = job.req.wait_fence = 0;
    struct { Header h; NativeAdrenoAbiSubmitScoped req; } scoped{{magic, NativeAdrenoMethodSubmit}, {}};
    scoped.req.buffer_count = 1;
    scoped.req.reserved = NativeAdrenoSubmitScopedImports;
    scoped.req.buffers[0] = {next, GVM_END - 4, 4};
    assert(!call(0, &scoped, sizeof(scoped), &ticket, sizeof(ticket)));
    const uint64_t oldest = ticket.fence;
    assert(published.size() == 13 && published[5] == 0xfffffffc && published[7] == 1);
    for (unsigned i = 1; i < SUBMIT_CMDS_MAX; ++i) assert(!submitJob());
    assert(submitJob() == kIOReturnBusy && wait(oldest) == kIOReturnTimeout);
    completed = issued;
    assert(!wait(oldest));
    assert(!beginCpu(next, again));
    assert(!submitJob());
    assert(!wait(oldest));
    completed = issued;
    SweetAdrenoUserClient peer{};
    assert(peer.initWithTask(2, nullptr, 0));
    connection = &peer;
    assert(wait(oldest) == kIOReturnBadArgument && wait(ticket.fence) == kIOReturnBadArgument);
    uint64_t peerBo = 0;
    assert(!create(peerBo) && !map(peerBo, GVM_BASE, 1));
    assert(submitJob() == kIOReturnBadArgument);
    scoped.req.buffers[0] = {peerBo, GVM_BASE, 4};
    assert(!call(0, &scoped, sizeof(scoped), &ticket, sizeof(ticket)));
    const uint64_t gap = ticket.fence;
    assert(wait(gap) == kIOReturnTimeout && drop(peerBo) == kIOReturnBusy);
    connection = &client;
    assert(wait(gap) == kIOReturnBadArgument);
    for (unsigned i = 0; i < 3 * SUBMIT_CMDS_MAX; ++i) {
        assert(!submitJob());
        completed = issued;
    }
    assert(!wait(oldest) && !wait(gap - 1) && !wait(gap + 1));
    assert(wait(gap) == kIOReturnBadArgument);
    connection = &peer;
    assert(!wait(gap) && wait(gap + 1) == kIOReturnBadArgument);
    connection = &client;
    job.req.wait_fence = oldest;
    assert(!submitJob());
    completed = issued;
    // Another client can advance the CP past the signed half-range while this client is idle.
    issued += 0x80000000u;
    completed = issued;
    assert(!wait(ticket.fence) && !submitJob());
    completed = issued;
    // A fault detected during close invalidates that work, but recovery has quiesced the CP.
    connection = &peer;
    assert(!call(0, &scoped, sizeof(scoped), &ticket, sizeof(ticket)));
    const unsigned beforeRecovery = epoch;
    fault = true;
    assert(!peer.clientClose() && !fault && epoch == beforeRecovery + 1 && !a630_dev.lost);
    assert(pages.size() == 2 && live == 1);
    peer.free();
    connection = &client;
    assert(wait(oldest) == kIOReturnIOError && submitJob() == kIOReturnIOError);
    job.req.wait_fence = 0;
    issued = completed = UINT32_MAX - 1;
    assert(!submitJob() && ticket.fence == UINT32_MAX);
    const uint64_t wrapped = (1ull << 32) + 1;
    assert(!submitJob() && issued == 1 && ticket.fence == wrapped);
    completed = UINT32_MAX;
    assert(!wait(UINT32_MAX) && wait(wrapped) == kIOReturnTimeout && drop(next) == kIOReturnBusy);
    assert(wait(1) == kIOReturnBadArgument && wait(1ull << 32) == kIOReturnBadArgument);
    completed = issued;
    job.req.wait_fence = wrapped;
    assert(!submitJob() && ticket.fence == wrapped + 1);
    onWait = [&] {
        assert(submitJob() == kIOReturnNotReady && drop(next) == kIOReturnNotReady);
        assert(pages.size() == 2 && live == 1);
        completed = issued;
    };
    assert(!client.clientClose() && !client.clientClose() && !gClientPids[0].count);
    assert(issued == completed && submitJob() == kIOReturnNotReady);
    view(again.token, kIOReturnNotReady);
    assert(endCpu(next, again.token) == kIOReturnNotReady);
    assert(openQueue() == kIOReturnNotReady && closeQueue(firstQueue) == kIOReturnNotReady);
    assert(call(0, &statusHdr, 8, &status, 16) == kIOReturnNotReady);
    assert(create(second) == kIOReturnNotReady && !live && pages.empty());
    assert(gvm_nfree == 1 && gvm_free[0].start == GVM_BASE && gvm_free[0].size == GVM_END - GVM_BASE);
    client.free();
    // A plain close timeout differs from a completed reset: the CP can still use these pages.
    SweetAdrenoUserClient slow{};
    assert(slow.initWithTask(3, nullptr, 0));
    connection = &slow;
    assert(!create(next) && !map(next, GVM_BASE, 3) && !beginCpu(next, cpu));
    auto *pinned = view(cpu.token);
    scoped.req.buffers[0] = {next, GVM_BASE, 4};
    assert(!call(0, &scoped, sizeof(scoped), &ticket, sizeof(ticket)));
    assert(!slow.clientClose() && completed != issued && !a630_dev.lost);
    slow.free();
    pinned->release();
    assert(live == 1 && pages.size() == 2);
    // Only the harness can now stop the simulated CP and discard the retained fixture.
    completed = issued;
    sweet_gpu_lock();
    sweet_gpu_vm_unmap(GVM_BASE, alloc.req.bytes);
    sweet_gpu_iova_free(GVM_BASE, alloc.req.bytes);
    sweet_gpu_unlock();
    pinned->release();
    assert(!live && pages.empty());
    // Failed recovery after a full ring must not publish a ticket or advance WPTR.
    const auto before = hwWptr;
    const uint64_t va = GVM_BASE;
    const uint32_t words = 4;
    ringFull = true;
    recover = false;
    sweet_gpu_lock();
    assert(!sweet_gpu_submit(&va, &words, 1) && a630_dev.lost && hwWptr == before && issued == completed);
    sweet_gpu_unlock();
    std::puts("PASS A640 NTNL: BOs, queues, timer, leases, PM4 ring wrap, ABI exclusion, retired spans, CP rollover, recovery and drain");
}
