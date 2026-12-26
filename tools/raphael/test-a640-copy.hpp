// Included only when test-official-gpu.py is given a NativeMetal source tree.
#pragma once
#include "copy.hpp"
#include <algorithm>

extern "C" size_t a640_test_plan(bool, uint16_t, uint8_t *, size_t);
extern "C" void a640_test_queue(uintptr_t, const uint8_t *, size_t, const nm::a640::Texture *,
                                const nm::a640::Texture *, const nm::a640::Mapping *, uint64_t, uint8_t *, size_t);

static std::vector<uint8_t> readPlan(bool full, uint16_t opcode = NM_CMD_BLIT_COPY_TEXTURE) {
    std::vector<uint8_t> batch(4096);
    batch.resize(a640_test_plan(full, opcode, batch.data(), batch.size()));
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
        auto status = nm::a640::emit_blit(ctx, bytes, &src, dst, ib, offset, cpu, out);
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
static auto decodeBlit(std::span<const uint8_t> bytes, const nm::a640::Texture *src,
                       const nm::a640::Texture &dst, uint64_t va) {
    assert(!bytes.empty() && !(bytes.size() & 3) && bytes.size() <= nm::a640::slot_bytes - 16);
    std::vector<uint32_t> words(bytes.size() / 4);
    std::memcpy(words.data(), bytes.data(), bytes.size());
    const auto &d = dst.descriptor;
    std::map<unsigned, uint32_t> regs;
    bool marker = false, blit = false, flushed = false;
    for (size_t i = 0; i < words.size();) {
        const auto header = words[i++], type = header >> 28;
        assert(type == 4 || type == 7);
        const auto count = header & (type == 4 ? 0x7fu : 0x7fffu);
        assert(count <= words.size() - i && __builtin_parity(header & (type == 4 ? 0xff : 0xffff)));
        if (type == 4) {
            const auto reg = (header >> 8) & 0x3ffff;
            assert(marker && !blit && __builtin_parity(reg | ((header >> 27 & 1) << 18)));
            for (unsigned k = 0; k < count; ++k) assert(regs.emplace(reg + k, words[i + k]).second);
        } else if (((header >> 16) & 0x7f) == 0x65) {
            assert(!marker && i == 1 && count == 1 && words[i] == 12);
            marker = true;
        } else if (((header >> 16) & 0x7f) == 44) {
            assert(marker && !blit && count == 1 && words[i] == 3);
            assert(regs.at(0x8e04) == 0x04100000 && regs.at(0x8e07) == 0x10000000);
            assert(regs.at(0x8c00) == (src ? 0x00f03000 : 0x00f03080) && regs.at(0x8400) == regs.at(0x8c00));
            assert(!regs.at(0x8c01) && regs.at(0xacc0) == 0xf180 && !regs.count(0xb2d2));
            assert(regs.at(0x8c18) == dst.backing.map.iova && !regs.at(0x8c19));
            assert(regs.at(0x8c1a) * 64 == d.stride_bytes && !regs.at(0x8405));
            assert(regs.at(0x8406) == ((d.width - 1) | ((d.height - 1) << 16)));
            if (src) {
                const auto &s = src->descriptor;
                assert(regs.at(0x8c17) == 48 && !regs.count(0x8c2c));
                assert(regs.at(0xb4c2) == src->backing.map.iova && !regs.at(0xb4c3));
                assert(regs.at(0xb4c1) == (s.width | (s.height << 15)));
                assert((regs.at(0xb4c4) >> 9) * 64 == s.stride_bytes);
                assert(regs.at(0x8402) == (s.width - 1) * 256 && regs.at(0x8404) == (s.height - 1) * 256);
            } else {
                assert(regs.at(0x8c17) == (d.pixel_format == NM_FMT_BGRA8_UNORM ? 0x430 : 0x30));
                for (unsigned k = 0; k < 4; ++k) assert(regs.at(0x8c2c + k) <= 255 && !regs.count(0x8401 + k));
                for (unsigned k = 0; k < 5; ++k) assert(!regs.count(0xb4c0 + k));
            }
            blit = true;
        } else if (((header >> 16) & 0x7f) == 0x46 && count == 4) {
            assert(blit && !flushed && words[i] == 29 && words[i + 1] == va + 1008 && !words[i + 2] && !words[i + 3]);
            flushed = true;
        }
        i += count;
    }
    assert(flushed);
    return regs;
}

// Two distinct, real planner records must lower to the same solid fill. Then
// keep the wire structure and CRC valid while breaking the A640 contract.
static void checkClears(bool full, const nm::a640::Context &ctx, const nm::a640::Texture &src,
                        const nm::a640::Texture &dst, const nm::a640::Mapping &ib, std::span<uint8_t> cpu) {
    const size_t offset = full ? 3072 : 0;
    std::vector<uint8_t> direct;
    for (auto opcode : {NM_CMD_BLIT_CLEAR_TEXTURE, NM_CMD_BEGIN_PASS}) {
        const auto original = readPlan(full, opcode);
        NmCommandBatchHeader h;
        std::memcpy(&h, original.data(), sizeof(h));
        NativeAdrenoAbiSubmit out{};
        std::fill(cpu.begin(), cpu.end(), 0xa5);
        assert(nm::a640::emit_blit(ctx, original, nullptr, dst, ib, offset, cpu, out) == NM_EMIT_OK);
        const auto &entry = out.buffers[0];
        assert(out.buffer_count == 1 && entry.handle == ib.map.handle && entry.iova == ib.map.iova + offset);
        const auto bytes = cpu.subspan(offset, entry.bytes);
        const auto regs = decodeBlit(bytes, nullptr, dst, entry.iova);
        assert(regs.at(0x8c2c) == 64 && regs.at(0x8c2d) == 128 && regs.at(0x8c2e) == 191 && regs.at(0x8c2f) == 255);
        if (direct.empty()) direct.assign(bytes.begin(), bytes.end());
        else assert(std::equal(direct.begin(), direct.end(), bytes.begin(), bytes.end()));
        std::fill(bytes.begin(), bytes.end(), 0xa5);
        auto reject = [&](std::vector<uint8_t> bad, const nm::a640::Texture *source = nullptr) {
            const auto crc = nm_command_batch_compute_checksum(bad.data(), bad.size());
            std::memcpy(bad.data() + offsetof(NmCommandBatchHeader, checksum), &crc, sizeof(crc));
            assert(nm_command_batch_validate(bad.data(), bad.size(), ctx.generation) == NM_EMIT_OK);
            out.buffer_count = 1;
            assert(nm::a640::emit_blit(ctx, bad, source, dst, ib, offset, cpu, out) != NM_EMIT_OK);
            assert(!out.buffer_count && !out.buffers[0].handle);
            assert(std::all_of(cpu.begin(), cpu.end(), [](uint8_t v) { return v == 0xa5; }));
        };
        reject(original, &src);
        auto change = [&](size_t pos) {
            auto bad = original;
            bad.at(pos) ^= 1;
            reject(bad);
        };
        change(h.relocs_offset + offsetof(NmRelocEntry, access_flags));
        change(h.resources_offset + offsetof(NmResourceToken, generation));
        change(h.commands_offset + offsetof(NmCommandRecord, flags));
        const size_t args = h.commands_offset + offsetof(NmCommandRecord, inline_args);
        if (opcode == NM_CMD_BLIT_CLEAR_TEXTURE) {
            for (size_t pos : {0, 8, 16, 20, 22, 25, 29, 33, 37}) change(args + pos);
            continue;
        }
        using Pass = NmRenderPassBeginPayload;
        using Att = NmRenderPassAttachmentDesc;
        const size_t color = h.payload_offset + offsetof(Pass, colors);
        change(h.relocs_offset + offsetof(NmRelocEntry, command_index));
        change(args + 16);
        change(h.commands_offset + sizeof(NmCommandRecord) + offsetof(NmCommandRecord, pass_id));
        change(h.commands_offset + sizeof(NmCommandRecord) + offsetof(NmCommandRecord, opcode));
        for (size_t pos : {offsetof(Pass, color_count), offsetof(Pass, has_depth_stencil), offsetof(Pass, render_width),
                           offsetof(Pass, sample_count), offsetof(Pass, render_mode), offsetof(Pass, reserved),
                           offsetof(Pass, stencil_clear_value), offsetof(Pass, depth_stencil)}) change(h.payload_offset + pos);
        for (size_t pos : {offsetof(Att, va), offsetof(Att, size_bytes), offsetof(Att, width), offsetof(Att, height),
                           offsetof(Att, stride_bytes), offsetof(Att, array_pitch_bytes), offsetof(Att, pixel_format),
                           offsetof(Att, layout), offsetof(Att, load_action), offsetof(Att, store_action),
                           offsetof(Att, sample_count), offsetof(Att, flags), sizeof(Att)}) change(color + pos);
        // A draw between BeginPass and EndPass must never be silently discarded.
        auto extra = original;
        NmCommandRecord draw{};
        draw.opcode = NM_CMD_DRAW_PRIMITIVES;
        draw.flags = NM_CMD_FLAG_IN_UNSPLITTABLE_PASS;
        std::memcpy(&draw.pass_id, original.data() + h.commands_offset + offsetof(NmCommandRecord, pass_id), sizeof(draw.pass_id));
        const size_t at = h.commands_offset + sizeof(draw);
        extra.insert(extra.begin() + at, sizeof(draw), 0);
        std::memcpy(extra.data() + at, &draw, sizeof(draw));
        ++h.command_count;
        h.commands_bytes += sizeof(draw);
        h.total_bytes += sizeof(draw);
        for (auto *pos : {&h.resources_offset, &h.relocs_offset, &h.fences_offset, &h.payload_offset})
            if (*pos >= at) *pos += sizeof(draw);
        std::memcpy(extra.data(), &h, sizeof(h));
        reject(extra);
    }
}
