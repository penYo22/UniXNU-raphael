// Offline IOKit and GPU shims for the replayed Sweet user client (test-official-gpu.py).
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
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
       kIOReturnNotReady, kIOReturnNoSpace, kIOReturnBusy, kIOReturnNotPermitted, kIOReturnUnsupported };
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
static struct { bool ready = true, lost = false; uint32_t hangs = 0; } a630_dev;
static struct { bool a640; uint32_t chipid; } board{true, 0x06040001}, *gb = &board;
static struct { unsigned mhz; } gpu_levels[] = {{710}};
static uint32_t a630_level_max, a630_suspends;
enum { gmu, GMU_AO_COUNTER_H, GMU_AO_COUNTER_L };
static uint64_t timer;
static uint32_t gpu_rd(unsigned base, unsigned reg) {
    assert(gpuLock.held && base == gmu && !a630_dev.lost);
    assert(reg == GMU_AO_COUNTER_H || reg == GMU_AO_COUNTER_L);
    const uint64_t ticks = timer++;
    return reg == GMU_AO_COUNTER_H ? uint32_t(ticks >> 32) : uint32_t(ticks);
}
static bool sweet_gpu_fence_done(uint32_t) { std::abort(); }
static unsigned sweet_gpu_fence_last() { return 0; }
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

// The allocator's only printf reports a lost range; fail the test on that path.
#define printf(...) std::abort()
#include "sweet-bo.inc"
#undef printf

bool SweetAdrenoUserClient::waitFence(uint32_t, uint64_t) { std::abort(); }
IOReturn SweetAdrenoUserClient::cpuPrep(sweet_msm_gem_cpu_prep *) { std::abort(); }
IOReturn SweetAdrenoUserClient::submit(sweet_msm_gem_submit *) { std::abort(); }
IOReturn SweetAdrenoUserClient::waitFenceCall(sweet_msm_wait_fence *) { std::abort(); }
IOReturn SweetAdrenoUserClient::surfaceBo(sweet_gpu_surface_bo *) { std::abort(); }
IOReturn SweetAdrenoUserClient::boSync(sweet_gpu_bo_sync *) { std::abort(); }

int main() {
    static_assert(sizeof(SweetAdrenoUserClient) <= 16384, "user client grew beyond one page");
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
    auto call = [&](uint32_t sel, const void *in, size_t n, void *out, size_t cap) {
        IOExternalMethodArguments args{in, n, out, cap};
        auto ret = client.externalMethod(sel, &args, nullptr, nullptr, nullptr);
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
        assert(client.clientMemoryForType(token, &options, &md) == expected && !gpuLock.held);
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
    assert(!call(SWEET_GPU_SEL_GEM_CLOSE, &close, sizeof(close), nullptr, 0));
    assert(!client.clientClose() && !client.clientClose() && !gClientPids[0].count);
    view(again.token, kIOReturnNotReady);
    assert(endCpu(next, again.token) == kIOReturnNotReady);
    assert(openQueue() == kIOReturnNotReady && closeQueue(firstQueue) == kIOReturnNotReady);
    assert(call(0, &statusHdr, 8, &status, 16) == kIOReturnNotReady);
    assert(create(second) == kIOReturnNotReady && !live && pages.empty());
    assert(gvm_nfree == 1 && gvm_free[0].start == GVM_BASE && gvm_free[0].size == GVM_END - GVM_BASE);
    client.free();
    std::puts("PASS A640 NTNL: queues, status, timer rollover, CPU leases, PTE rollback, slot reuse, ABI1 and close");
}
