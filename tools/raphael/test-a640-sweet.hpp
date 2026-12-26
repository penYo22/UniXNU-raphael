// Host stand-ins for the IOKit symbols used by sweet.rs. The type-0 client,
// NTNL dispatch, descriptor lookups, command ring and close path are replayed.
#pragma once

namespace replay {
enum Case { normal, full, conflict, denied, noProbe, badInfo, shortAlloc, wrongVa,
            badLease, mapFailed, shortView, unmapFailed, leaseFailed, lost, abandon, stale };
static struct Fixture {
    Case which;
    SweetAdrenoUserClient *client;
    unsigned releases, closes, probes, allocations, collisions, submits, frees, leaseEnds;
    uint64_t firstTicket;
    std::vector<uint64_t> va;
    std::map<uint32_t, IOMemoryDescriptor *> views;
    std::map<uint64_t, IOMemoryDescriptor *> memory;
} f;

// Model only a decoded full, linear BLIT. Fetch the IB via the actual ring
// pointer and use GPU addresses and pitches from its register writes. This
// checks CPU packing and readback, not hardware execution or coherency.
static void retire() {
    assert(f.va.size() == 3 && published.size() == 13 && !published[6] && published[5] == f.va[2]);
    auto src = testTexture(f.which == full, false), dst = testTexture(f.which == full, true);
    src.backing.map.iova = f.va[0];
    dst.backing.map.iova = f.va[1];
    auto &ib = f.memory.at(published[5])->storage;
    assert(published[7] <= 252);
    const auto regs = decodeCopy(std::span(ib).first(published[7] * 4), src, dst, published[5]);
    auto &from = f.memory.at(regs.at(0xb4c2))->storage;
    auto &to = f.memory.at(regs.at(0x8c18))->storage;
    const size_t rows = regs.at(0xb4c1) >> 15, n = (regs.at(0xb4c1) & 0x7fffu) * 4;
    const size_t read = (regs.at(0xb4c4) >> 9) * 64, write = regs.at(0x8c1a) * 64;
    assert(read >= n && write >= n && rows * read <= from.size() && rows * write <= to.size());
    for (size_t y = 0; y < rows; ++y) {
        const auto *p = from.data() + y * read;
        assert(std::all_of(p + n, p + read, [](uint8_t b) { return !b; }));
        std::memcpy(to.data() + y * write, p, n);
    }
    completed = issued;
}

extern "C" {
uint32_t mach_task_self_ = 47;
void *IOServiceMatching(const char *name) {
    assert(!std::strcmp(name, SWEET_GPU_SERVICE_NAME));
    return &f;
}
uint32_t IOServiceGetMatchingService(uint32_t mainPort, void *match) {
    assert(!mainPort && match == &f);
    return 21;
}
int IOObjectRelease(uint32_t service) {
    assert(service == 21 && !f.releases++);
    return 0;
}
int IOServiceOpen(uint32_t service, uint32_t task, uint32_t kind, uint32_t *port) {
    assert(service == 21 && task == mach_task_self_ && !kind && !f.client);
    if (f.which == denied) return kIOReturnNotPermitted;
    f.client = new SweetAdrenoUserClient{};
    assert(f.client->initWithTask(task, nullptr, kind));
    *port = 91;
    return 0;
}
int IOServiceClose(uint32_t port) {
    assert(port == 91 && f.client && !f.closes++);
    assert(!f.client->clientClose());
    f.client->free();
    delete f.client;
    f.client = nullptr;
    return 0;
}
int IOConnectMapMemory64(uint32_t port, uint32_t token, uint32_t task, uint64_t *va,
                         uint64_t *len, uint32_t opts) {
    assert(port == 91 && task == mach_task_self_ && opts == 1 && !*va && !*len);
    if (f.which == mapFailed && f.va.size() == 2) return kIOReturnNoMemory;
    IOMemoryDescriptor *md = nullptr;
    IOOptionBits options = ~0u;
    assert(!f.client->clientMemoryForType(token, &options, &md) && md && !options);
    assert(f.views.emplace(token, md).second && f.memory.emplace(f.va.back(), md).second);
    *va = reinterpret_cast<uintptr_t>(md->storage.data());
    *len = f.which == shortView && f.va.size() == 3 ? 4095 : md->storage.size();
    return 0;
}
int IOConnectUnmapMemory64(uint32_t port, uint32_t token, uint32_t task, uint64_t va) {
    assert(port == 91 && task == mach_task_self_);
    IOMemoryDescriptor *md = nullptr;
    IOOptionBits options = 0;
    assert(!f.client->clientMemoryForType(token, &options, &md) && f.views.at(token) == md);
    assert(va == reinterpret_cast<uintptr_t>(md->storage.data()));
    md->release(); // descriptor lookup
    if (f.which == unmapFailed && token == 0x80000003u) return kIOReturnIOError;
    f.views.erase(token);
    md->release(); // actual CPU view
    return 0;
}

int IOConnectCallStructMethod(uint32_t port, uint32_t selector, const uint8_t *wire, size_t len,
                              uint8_t *out, size_t *outLen) {
    assert(port == 91 && !selector && len >= 8 && len <= 4096 && bool(out) == bool(outLen));
    uint32_t header[2];
    std::memcpy(header, wire, sizeof(header));
    assert(header[0] == 0x4e544e4c);
    const auto op = header[1];
    if (op == UINT32_MAX) {
        assert(!f.probes++);
        if (f.which == noProbe) return kIOReturnUnsupported;
    } else assert(f.probes == 1);
    if (op == NativeAdrenoMethodWaitFence) {
        NativeAdrenoAbiWaitFence wait;
        assert(len == 8 + sizeof(wait));
        std::memcpy(&wait, wire + 8, sizeof(wait));
        if (wait.timeout_ns) { assert(!onWait); onWait = retire; }
    }
    if (op == NativeAdrenoMethodBoCpuUnmap) {
        NativeAdrenoAbiBoCpuUnmap end;
        std::memcpy(&end, wire + 8, sizeof(end));
        assert(!f.views.count(end.token)); // descriptor lookup must still have worked on user unmap
        if (f.which == leaseFailed && end.token == 0x80000003u) return kIOReturnIOError;
        ++f.leaseEnds;
    }
    if (op == NativeAdrenoMethodBoFree) {
        assert(completed == issued);
        ++f.frees;
    }
    IOExternalMethodArguments args{wire, len, out, outLen ? *outLen : 0};
    auto status = f.client->externalMethod(selector, &args, nullptr, nullptr, nullptr);
    if (op == NativeAdrenoMethodBoMap && status == kIOReturnNoSpace) {
        ++f.collisions;
        return int32_t(0xe00002dbu);
    }
    if (status) {
        if (op == NativeAdrenoMethodWaitFence && status == kIOReturnTimeout) return status;
        std::fprintf(stderr, "Sweet replay: case=%d op=%u status=%d\n", int(f.which), op, status);
        std::abort();
    }
    if (outLen) *outLen = args.structureOutputSize;
    if (op == NativeAdrenoMethodGetDeviceInfo && f.which == badInfo) {
        out[offsetof(NativeAdrenoAbiDeviceInfo, va_size)] ^= 1;
    } else if (op == NativeAdrenoMethodBoAlloc) {
        if (++f.allocations == 2 && f.which == shortAlloc) *outLen = 4;
    } else if (op == NativeAdrenoMethodBoMap) {
        uint64_t va;
        std::memcpy(&va, out, sizeof(va));
        assert(pages.at(va) == f.va.empty()); // source RO; destination and timestamp scratch RW
        f.va.push_back(va);
        if (f.which == wrongVa && f.va.size() == 2) out[1] ^= 0x10;
    } else if (op == NativeAdrenoMethodBoCpuMap && f.which == badLease && f.va.size() == 2) {
        out[offsetof(NativeAdrenoAbiBoCpuMapReply, bytes)] ^= 1;
    } else if (op == NativeAdrenoMethodSubmit) {
        ++f.submits;
        if (f.submits == 1) std::memcpy(&f.firstTicket, out, sizeof(f.firstTicket));
        if (f.which == stale && f.submits == 2) std::memcpy(out, &f.firstTicket, sizeof(f.firstTicket));
        if (f.which == lost) *outLen = 4;
    }
    return 0;
}
} // extern C
} // namespace replay

extern "C" void a640_test_session(bool full, bool openFailure, bool lost, bool abandon, bool stale);

static void testOwnedCopies() {
    using namespace replay;
    for (auto which : {normal, full, conflict, denied, noProbe, badInfo, shortAlloc, wrongVa, badLease,
                       mapFailed, shortView, unmapFailed, leaseFailed, lost, abandon, stale}) {
        f = {};
        f.which = which;
        const bool early = which >= denied && which <= shortView;
        const bool firstPending = which == lost || which == abandon;
        if (which == normal) issued = completed = UINT32_MAX - 1;
        if (which == conflict) assert(sweet_gpu_iova_reserve(GVM_END - 4096, 4096));
        a640_test_session(which == full, early, which == lost, which == abandon, which == stale);
        assert(!f.client && f.releases == 1 && f.closes == (which != denied) && !onWait);
        assert(f.probes == f.closes && f.submits == (early ? 0u : firstPending ? 1u : 2u));
        if (which == normal) assert(issued == 1 && completed == 1);
        if (which == conflict) sweet_gpu_iova_free(GVM_END - 4096, 4096);
        assert(f.collisions == (which == conflict));
        if (which == badInfo) assert(!f.allocations);
        if (which == badLease) assert(f.leaseEnds == 1 && f.frees == 1);
        if (which == mapFailed) assert(f.leaseEnds == 2 && f.frees == 2);
        if (which == shortView) assert(f.leaseEnds == 3 && f.frees == 3);
        if (firstPending || which == stale) {
            assert(!f.frees && f.leaseEnds == 3 && pendingCall && live == 3);
            tick();
            assert(pendingCall && live == 3);
            completed = issued;
            tick();
        } else if (which == unmapFailed || which == leaseFailed) {
            assert(f.leaseEnds == 2 && f.frees == 2);
            if (which == unmapFailed) {
                // Separate task-side mapping reference outlives the client in this model.
                assert(live == 1 && f.views.size() == 1);
                f.views.at(0x80000003u)->release();
                f.views.clear();
            }
        } else if (!early) assert(f.leaseEnds == 3 && f.frees == 3);
        assert(f.views.empty() && !live && pages.empty() && !pendingCall && !a630_dev.bytes_mapped);
        assert(gvm_nfree == 1 && gvm_free[0].start == GVM_BASE && gvm_free[0].size == GVM_END - GVM_BASE);
    }
    std::puts("PASS Sweet type-0 replay: A640 modeled pixels, IOVA collision, rollback, stale ticket, CP wrap and close (16 cases)");
}
