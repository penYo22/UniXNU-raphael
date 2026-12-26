// Included only when test-official-gpu.py is given a NativeMetal source tree.
#pragma once
#include "copy.hpp"
#include <algorithm>

extern "C" size_t a640_test_plan(bool, uint8_t *, size_t);
extern "C" void a640_test_queue(uintptr_t, const uint8_t *, size_t, const nm::a640::Texture *,
                                const nm::a640::Texture *, const nm::a640::Mapping *, uint64_t, uint8_t *, size_t);

static std::vector<uint8_t> readPlan(bool full) {
    std::vector<uint8_t> batch(4096);
    batch.resize(a640_test_plan(full, batch.data(), batch.size()));
    assert(nm_command_batch_validate(batch.data(), batch.size(), 7) == NM_EMIT_OK);
    return batch;
}

// Independent local allocation records. Never take the expected address or
// permissions from the serialized batch under test.
static nm::a640::Texture testTexture(bool full, bool dst) {
    const uint32_t w = full ? 1080 : 32, h = full ? 2340 : 16;
    const uint32_t stride = full ? (dst ? 4608 : 4352) : (dst ? 320 : 256);
    const uint64_t va = dst ? (full ? 0x82000000 : 0x80025000) : 0x80005000;
    const uint16_t fmt = full ? NM_FMT_BGRA8_UNORM : NM_FMT_RGBA8_UNORM;
    return {{}, {{dst ? 20u : 10u, 3, NM_RES_TEXTURE_2D, 0}, {va, 7, h * stride, 4096, 0},
                 {NM_COHERENCY_NON_COHERENT, 3, dst ? 3u : 1u, 3}, NM_LAYOUT_LINEAR, fmt, w, h, stride}};
}

static void checkRejectedCopies(nm::a640::Context ctx, std::vector<uint8_t> bytes, nm::a640::Texture src,
                                nm::a640::Texture dst, nm::a640::Mapping ib, std::span<uint8_t> cpu) {
    std::fill(cpu.begin(), cpu.end(), 0xa5);
    auto reject = [&](uint64_t offset = 0) {
        NativeAdrenoAbiSubmit out{};
        out.buffer_count = 1;
        auto status = nm::a640::emit_copy(ctx, bytes, src, dst, ib, offset, cpu, out);
        assert(status != NM_EMIT_OK && !out.buffer_count && !out.buffers[0].handle);
        assert(std::all_of(cpu.begin(), cpu.end(), [](uint8_t v) { return v == 0xa5; }));
        return status;
    };
    reject(64);
    reject(ib.bytes);
    reject(UINT64_MAX - 1023);
    ctx.device.chip_id = NM_ADRENO740_CHIP_ID;
    reject();
    ctx.device.chip_id = 0x06040001;
    auto saved = dst;
    dst.backing.map.permissions = 1;
    reject();
    dst = saved;
    dst.backing.map.handle = src.backing.map.handle;
    reject();
    dst = saved;
    dst.backing.map.iova = dst.descriptor.gpu_addr.va = ib.map.iova;
    reject();
    dst = saved;
    dst.backing.generation++;
    reject();
    dst = saved;
    dst.descriptor.token.generation++;
    reject();
    dst = saved;
    dst.descriptor.layout = NM_LAYOUT_UBWC_4;
    reject();
    dst = saved;
    dst.descriptor.gpu_addr.size_bytes--;
    reject();
    dst = saved;
    const auto original = bytes;
    bytes.back() ^= 1;
    assert(reject() == NM_EMIT_ERR_CHECKSUM_MISMATCH);
    NmCommandBatchHeader hdr;
    std::memcpy(&hdr, original.data(), sizeof(hdr));
    // A consistent checksum alone cannot authorize an indirect address or write.
    for (size_t off : {hdr.commands_offset + offsetof(NmCommandRecord, inline_args),
                       hdr.commands_offset + offsetof(NmCommandRecord, flags),
                       hdr.resources_offset + offsetof(NmResourceToken, generation),
                       hdr.relocs_offset + sizeof(NmRelocEntry) + offsetof(NmRelocEntry, access_flags)}) {
        bytes = original;
        bytes[off] ^= 1;
        const auto crc = nm_command_batch_compute_checksum(bytes.data(), bytes.size());
        std::memcpy(bytes.data() + offsetof(NmCommandBatchHeader, checksum), &crc, sizeof(crc));
        assert(nm_command_batch_validate(bytes.data(), bytes.size(), ctx.generation) == NM_EMIT_OK);
        reject();
    }
    bytes.resize(111);
    assert(reject() == NM_EMIT_ERR_BOUNDS_OVERFLOW);
}

// Read the packet stream as the CP would, without Mesa's register builders.
static auto decodeCopy(std::span<const uint8_t> bytes, const nm::a640::Texture &src,
                       const nm::a640::Texture &dst, uint64_t va) {
    assert(!bytes.empty() && !(bytes.size() & 3) && bytes.size() <= nm::a640::slot_bytes - 16);
    std::vector<uint32_t> words(bytes.size() / 4);
    std::memcpy(words.data(), bytes.data(), bytes.size());
    const auto &s = src.descriptor;
    const auto &d = dst.descriptor;
    std::map<unsigned, uint32_t> regs;
    bool copied = false, flushed = false;
    for (size_t i = 0; i < words.size();) {
        const auto header = words[i++], type = header >> 28;
        assert(type == 4 || type == 7);
        const auto count = header & (type == 4 ? 0x7fu : 0x7fffu);
        assert(count <= words.size() - i);
        if (type == 4) {
            for (unsigned k = 0; k < count; ++k) regs[((header >> 8) & 0x3ffff) + k] = words[i + k];
        } else if (((header >> 16) & 0x7f) == 44) {
            assert(!copied && count == 1 && words[i] == 3);
            assert(regs.at(0xb4c2) == src.backing.map.iova && regs.at(0x8c18) == dst.backing.map.iova);
            assert(!regs.at(0xb4c3) && !regs.at(0x8c19));
            assert(regs.at(0xb4c1) == (s.width | (s.height << 15)));
            assert(regs.at(0x8406) == ((s.width - 1) | ((s.height - 1) << 16)));
            assert((regs.at(0xb4c4) >> 9) * 64 == s.stride_bytes && regs.at(0x8c1a) * 64 == d.stride_bytes);
            assert(regs.at(0x8402) == (s.width - 1) * 256 && regs.at(0x8404) == (s.height - 1) * 256);
            copied = true;
        } else if (((header >> 16) & 0x7f) == 0x46 && count == 4) {
            assert(copied && !flushed && words[i] == 29 && words[i + 1] == va + 1008 && !words[i + 2]);
            flushed = true;
        }
        i += count;
    }
    assert(flushed);
    return regs;
}
