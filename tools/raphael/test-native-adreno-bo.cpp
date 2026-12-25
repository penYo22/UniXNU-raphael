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
    void retain() { std::abort(); }
    void release() { --live; delete this; }
};
using IOBufferMemoryDescriptor = IOMemoryDescriptor;
static struct { bool ready = true; } a630_dev;
static bool sweet_gpu_ready() { return a630_dev.ready; }
static bool sweet_gpu_param(uint32_t key, uint64_t *out) {
    assert(gpuLock.held);
    switch (key) {
    case 1: *out = 640; break;
    case 2: case 6: *out = 0x100000; break;
    case 3: *out = 0x06040001; break;
    case SWEET_MSM_PARAM_VA_START: case SWEET_MSM_PARAM_VA_SIZE: *out = 0x80000000; break;
    default: return false;
    }
    return true;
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
    struct { Header h; NativeAdrenoAbiBoAlloc req; } alloc{{magic, NativeAdrenoMethodBoAlloc}, {4096, 12, 0}};
    auto create = [&](uint64_t &h) { return call(0, &alloc, sizeof(alloc), &h, sizeof(h)); };
    auto drop = [&](uint64_t h) {
        struct { Header h; NativeAdrenoAbiBoFree req; } msg{{magic, NativeAdrenoMethodBoFree}, {h}};
        return call(0, &msg, sizeof(msg), nullptr, 0);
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
    sweet_gem_close close{1, 0};
    assert(call(SWEET_GPU_SEL_GEM_CLOSE, &close, sizeof(close), nullptr, 0) == kIOReturnBadArgument);
    assert(map(first, 0, 1) == kIOReturnBadArgument && map(first, GVM_BASE, 5) == kIOReturnBadArgument);
    assert(map(first, UINT64_MAX - 4095, 1) != 0 && pages.empty());
    assert(!map(first, GVM_BASE, 1) && pages.size() == 1 && pages.at(GVM_BASE));
    assert(map(first, GVM_BASE + 4096, 3) == kIOReturnBusy);
    assert(map(second, GVM_BASE, 3) == kIOReturnNoSpace);
    assert(!map(second, GVM_BASE + 4096, 3) && !pages.at(GVM_BASE + 4096));
    assert(!drop(first) && drop(first) == kIOReturnBadArgument && !drop(second) && pages.empty());

    // Force slot reuse, then fail the second PTE and retry at the top of the aperture.
    uint64_t next;
    for (unsigned i = 2; i < GEM_MAX; ++i) assert(!create(next) && !drop(next));
    alloc.req.bytes = 8192;
    assert(!create(next) && next != first && drop(first) == kIOReturnBadArgument);
    failAt = GVM_END - 4096;
    assert(map(next, GVM_END - 8192, 3) == kIOReturnNoMemory && pages.empty());
    failAt = 0;
    assert(!map(next, GVM_END - 8192, 3));
    sweet_msm_gem_new legacy{4096, 0, 0};
    assert(!call(SWEET_GPU_SEL_GEM_NEW, &legacy, sizeof(legacy), &legacy, sizeof(legacy)));
    assert(legacy.handle && pages.size() == 6);
    close.handle = legacy.handle;
    assert(!call(SWEET_GPU_SEL_GEM_CLOSE, &close, sizeof(close), nullptr, 0));
    assert(!client.clientClose() && !client.clientClose() && !gClientPids[0].count);
    assert(create(second) == kIOReturnNotReady && !live && pages.empty());
    assert(gvm_nfree == 1 && gvm_free[0].start == GVM_BASE && gvm_free[0].size == GVM_END - GVM_BASE);
    client.free();
    std::puts("PASS A640 NTNL: exact BO mappings, permissions, reuse, rollback, ABI1 isolation and close");
}
