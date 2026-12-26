#include "copy.hpp"

#include <bit>
#include <cmath>
#include <cstring>

// Mesa 85fda3b36405bcaea8bffc64aa4f2651dc90770d, via NativeMetal's
// generated register headers. No A7xx renderer or register packer is linked.
#define FD_NO_DEPRECATED_PACK 1
static constexpr uint32_t fui(float v) { return std::bit_cast<uint32_t>(v); }
#include "adreno_common.xml.h"
#include "adreno_pm4.xml.h"
#include "a6xx_enums.xml.h"
#include "a7xx_enums.xml.h" // types referenced by the combined register XML
#include "a6xx_descriptors.xml.h"
#include "a6xx.xml.h"
#include "freedreno_pm4.h"

namespace nm::a640 {
namespace {
constexpr uint64_t first_va = 0x80000000ull, end_va = 0x100000000ull;
constexpr uint32_t page = 4096;

bool supported(const Context &c) {
    const auto &p = c.params;
    const auto &d = c.device;
    return c.generation && p.abi_version == NativeAdrenoAbiVersion && p.input_bits == 32 &&
           p.output_bits == 36 && !p.flags && p.max_bo_bytes && p.max_bo_bytes <= (256ull << 20) &&
           d.chip_id == 0x06040001 && d.va_start == first_va && d.va_size == end_va - first_va &&
           d.gmem_base == 0x100000 && d.gmem_bytes == 0x100000 && d.uche_trap_base == 0x0001fffffffff000ull &&
           !d.ubwc_version && !d.ubwc_swizzle && !d.macrotile_mode && !d.highest_bank_bit &&
           d.flags == NativeAdrenoDeviceClientIova && !d.reserved;
}

bool mapped(const Context &ctx, const Mapping &b, bool write) {
    const auto &m = b.map;
    return b.generation == ctx.generation && m.handle && b.bytes && b.bytes <= ctx.params.max_bo_bytes &&
           m.iova >= first_va && m.iova < end_va && b.bytes <= end_va - m.iova &&
           !((m.iova | b.bytes) & (page - 1)) && (m.permissions == 3 || (!write && m.permissions == 1)) &&
           !m.writeback && m.shareability == 2 && !m.reserved;
}

bool distinct(const Mapping &a, const Mapping &b) {
    return a.map.handle != b.map.handle &&
           (a.map.iova + a.bytes <= b.map.iova || b.map.iova + b.bytes <= a.map.iova);
}

bool linear(const Texture &t, bool write) {
    const auto &d = t.descriptor;
    const auto &addr = d.gpu_addr;
    const auto &vis = d.visibility;
    constexpr unsigned explicit_sync = NM_VIS_REQUIRES_CPU_CLEAN_BEFORE_GPU | NM_VIS_REQUIRES_CPU_INVALIDATE_AFTER_GPU;
    return d.token.id && d.token.generation && d.token.kind == NM_RES_TEXTURE_2D && !d.token.flags &&
           addr.va == t.backing.map.iova && addr.address_space_generation == t.backing.generation &&
           addr.align_bytes == page && !addr.flags && addr.size_bytes <= t.backing.bytes &&
           vis.coherency_mode == NM_COHERENCY_NON_COHERENT && vis.capability_flags == explicit_sync &&
           !(vis.cpu_access_mask & ~3u) && !(vis.gpu_access_mask & ~t.backing.map.permissions) &&
           (vis.gpu_access_mask & (write ? 2u : 1u)) && d.layout == NM_LAYOUT_LINEAR &&
           (d.pixel_format == NM_FMT_RGBA8_UNORM || d.pixel_format == NM_FMT_BGRA8_UNORM) &&
           d.width && d.width <= 0x4000 && d.height && d.height <= 0x4000 &&
           d.stride_bytes >= d.width * 4 && !(d.stride_bytes & 63) &&
           (d.stride_bytes >> 6) <= (write ? 0xffffu : 0x7fffu) &&
           uint64_t(d.stride_bytes) * d.height <= addr.size_bytes;
}

// The upstream validator checks table lengths, offsets, CRC and generations.
// Compare its padding-free wire records to the live registry before encoding.
NmEmitStatus validate_copy(std::span<const uint8_t> batch, const NmCommandBatchHeader &h,
                           const NmResourceDescriptor &src, const NmResourceDescriptor &dst) {
    if (h.command_count != 1 || h.resource_count != 2 || h.reloc_count != 2 || h.payload_bytes)
        return NM_EMIT_ERR_UNSUPPORTED_FEATURE;
    NmCommandRecord cmd;
    std::memcpy(&cmd, batch.data() + h.commands_offset, sizeof(cmd));
    if (cmd.opcode != NM_CMD_BLIT_COPY_TEXTURE || cmd.flags != NM_CMD_FLAG_SAFE_SPLIT_POINT ||
        cmd.pass_id || cmd.resource_start || cmd.resource_count || cmd.payload_bytes || cmd.payload_offset)
        return NM_EMIT_ERR_UNSUPPORTED_FEATURE;
    if (cmd.inline_args[0] != src.gpu_addr.va || cmd.inline_args[1] != dst.gpu_addr.va ||
        cmd.inline_args[2] != (src.width | (uint64_t(src.height) << 32)) ||
        cmd.inline_args[3] != (src.stride_bytes | (uint64_t(dst.stride_bytes) << 32)) ||
        cmd.inline_args[4] != (src.pixel_format | (uint64_t(dst.pixel_format) << 16)))
        return NM_EMIT_ERR_INVALID_ARGUMENT;
    NmRelocEntry relocs[2];
    std::memcpy(relocs, batch.data() + h.relocs_offset, sizeof(relocs));
    if (relocs[0].resource_index == relocs[1].resource_index) return NM_EMIT_ERR_INVALID_ARGUMENT;
    for (unsigned i = 0; i < 2; ++i) {
        const auto &r = relocs[i];
        const auto &d = i ? dst : src;
        if (r.command_index || r.reserved || r.offset_in_resource || r.access_flags != (i ? 2u : 1u) ||
            r.expected_va != d.gpu_addr.va ||
            std::memcmp(&d, batch.data() + h.resources_offset + r.resource_index * sizeof(d), sizeof(d)))
            return NM_EMIT_ERR_INVALID_ARGUMENT;
    }
    return NM_EMIT_OK;
}

// Match NativeMetal's Sysmem UNORM8 conversion, including NaN -> 0.
uint32_t unorm8(uint32_t bits) {
    const float v = std::bit_cast<float>(bits);
    if (!(v > 0.0f)) return 0;
    if (v >= 1.0f) return 255;
    return uint32_t(std::lround(v * 255.0f));
}

struct Clear { uint32_t rgba[4]; };

NmEmitStatus validate_clear(std::span<const uint8_t> batch, const NmCommandBatchHeader &h,
                            const NmResourceDescriptor &d, Clear &clear) {
    const bool pass = h.command_count == 2;
    if ((!pass && h.command_count != 1) || h.resource_count != 1 || h.reloc_count != 1 ||
        h.payload_bytes != (pass ? sizeof(NmRenderPassBeginPayload) : 0u))
        return NM_EMIT_ERR_UNSUPPORTED_FEATURE;
    const uint32_t access = pass ? 3u : 2u;
    const NmRelocEntry reloc{0, 0, 0, d.gpu_addr.va, access, 0};
    if ((d.visibility.gpu_access_mask & access) != access ||
        std::memcmp(&d, batch.data() + h.resources_offset, sizeof(d)) ||
        std::memcmp(&reloc, batch.data() + h.relocs_offset, sizeof(reloc)))
        return NM_EMIT_ERR_INVALID_ARGUMENT;

    const auto *commands = batch.data() + h.commands_offset;
    NmCommandRecord cmd;
    std::memcpy(&cmd, commands, sizeof(cmd));
    if (!pass) {
        if (cmd.opcode != NM_CMD_BLIT_CLEAR_TEXTURE || cmd.flags != NM_CMD_FLAG_SAFE_SPLIT_POINT ||
            cmd.pass_id || cmd.resource_start || cmd.resource_count != 1 || cmd.payload_offset || cmd.payload_bytes)
            return NM_EMIT_ERR_UNSUPPORTED_FEATURE;
        const auto &args = cmd.inline_args;
        if (args[0] != d.gpu_addr.va || args[1] != (d.width | (uint64_t(d.height) << 32)) ||
            args[2] != (d.stride_bytes | (uint64_t(d.pixel_format) << 32) | (uint64_t(d.layout) << 48)))
            return NM_EMIT_ERR_INVALID_ARGUMENT;
        // BlitClearTexture already carries the four raw A2D channel values.
        for (unsigned i = 0; i < 4; ++i) {
            clear.rgba[i] = uint32_t(args[3 + i / 2] >> (32 * (i % 2)));
            if (clear.rgba[i] > 255) return NM_EMIT_ERR_INVALID_ARGUMENT;
        }
        return NM_EMIT_OK;
    }

    // Only an empty Clear+Store pass is equivalent to a full solid fill. Match
    // every field, including unused attachments, pass flags and trailing data.
    const auto id = cmd.pass_id;
    const NmCommandRecord expected[] = {
        {NM_CMD_BEGIN_PASS, NM_CMD_FLAG_IN_UNSPLITTABLE_PASS, id, 0, 0, 0,
         sizeof(NmRenderPassBeginPayload), {id, 1}},
        {NM_CMD_END_PASS, NM_CMD_FLAG_SAFE_SPLIT_POINT, id, 0, 0, 0, 0, {id}},
    };
    if (!id || std::memcmp(commands, expected, sizeof(expected))) return NM_EMIT_ERR_UNSUPPORTED_FEATURE;
    NmRenderPassBeginPayload payload{};
    payload.color_count = payload.sample_count = 1;
    payload.render_mode = NM_RENDER_MODE_SYSMEM;
    payload.render_width = d.width;
    payload.render_height = d.height;
    auto &color = payload.colors[0];
    color = {d.gpu_addr.va, d.gpu_addr.size_bytes, d.width, d.height, d.stride_bytes,
             d.stride_bytes * d.height, d.pixel_format, d.layout, NM_LOAD_ACTION_CLEAR,
             NM_STORE_ACTION_STORE, {}, 1, 0};
    const auto *raw = batch.data() + h.payload_offset;
    std::memcpy(color.clear_value, raw + offsetof(NmRenderPassBeginPayload, colors) +
                offsetof(NmRenderPassAttachmentDesc, clear_value), sizeof(color.clear_value));
    if (std::memcmp(raw, &payload, sizeof(payload))) return NM_EMIT_ERR_UNSUPPORTED_FEATURE;
    for (unsigned i = 0; i < 4; ++i) clear.rgba[i] = unorm8(color.clear_value[i]);
    return NM_EMIT_OK;
}
} // namespace

NmEmitStatus emit_blit(const Context &ctx, std::span<const uint8_t> batch,
                       const Texture *src, const Texture &dst, const Mapping &ib,
                       uint64_t slot_offset, std::span<uint8_t> ib_cpu,
                       NativeAdrenoAbiSubmit &submit) {
    submit = {};
    if (!supported(ctx)) return NM_EMIT_ERR_UNSUPPORTED_FEATURE;
    if (!mapped(ctx, dst.backing, true) || !mapped(ctx, ib, true) || !distinct(dst.backing, ib) ||
        (src && (!mapped(ctx, src->backing, false) || !distinct(src->backing, dst.backing) ||
                 !distinct(src->backing, ib))))
        return NM_EMIT_ERR_INVALID_ARGUMENT;
    if (slot_offset % slot_bytes || slot_offset > ib.bytes || slot_bytes > ib.bytes - slot_offset ||
        ib_cpu.size() < ib.bytes) return NM_EMIT_ERR_OUT_OF_CAPACITY;
    const auto &d = dst.descriptor;
    if (!linear(dst, true)) return NM_EMIT_ERR_UNSUPPORTED_FEATURE;
    auto status = nm_command_batch_validate(batch.data(), batch.size(), ctx.generation);
    if (status != NM_EMIT_OK) return status;
    NmCommandBatchHeader h;
    std::memcpy(&h, batch.data(), sizeof(h));
    if (h.backend_kind != NM_BACKEND_XNU_ADRENO || h.flags || h.feature_bits || h.fence_count)
        return NM_EMIT_ERR_UNSUPPORTED_FEATURE;
    Clear clear{};
    if (src) {
        const auto &s = src->descriptor;
        if (!linear(*src, false) || s.token.id == d.token.id || s.pixel_format != d.pixel_format ||
            s.width != d.width || s.height != d.height) return NM_EMIT_ERR_UNSUPPORTED_FEATURE;
        status = validate_copy(batch, h, s, d);
    } else {
        status = validate_clear(batch, h, d, clear);
    }
    if (status != NM_EMIT_OK) return status;

    // Copies preserve bytes. Only solid clears convert logical RGBA to the
    // destination's storage order, via the A6xx linear color swap field.
    const auto fmt = FMT6_8_8_8_8_UNORM;
    const auto swap = !src && d.pixel_format == NM_FMT_BGRA8_UNORM ? WXYZ : WZYX;
    const uint32_t ctrl = A6XX_RB_A2D_BLT_CNTL_MASK(15) | A6XX_RB_A2D_BLT_CNTL_COLOR_FORMAT(fmt) |
                          A6XX_RB_A2D_BLT_CNTL_IFMT(R2D_UNORM8) | (src ? 0u : A6XX_RB_A2D_BLT_CNTL_SOLID_COLOR);
    const uint64_t va = ib.map.iova + slot_offset;
    const uint32_t scratch = uint32_t(va + slot_bytes - 16);
    const auto idle = pm4_pkt7_hdr(CP_WAIT_FOR_IDLE, 0);
    const uint32_t begin[] = {
        pm4_pkt7_hdr(CP_SET_MARKER, 1), A6XX_CP_SET_MARKER_0_MODE(RM6_BLIT2DSCALE), idle,
        pm4_pkt4_hdr(REG_A6XX_RB_CCU_CNTL, 1), A6XX_RB_CCU_CNTL_COLOR_OFFSET(2 * 65536),
    };
    const uint32_t setup[] = {
        pm4_pkt4_hdr(REG_A6XX_RB_A2D_BLT_CNTL, 1), ctrl,
        pm4_pkt4_hdr(REG_A6XX_GRAS_A2D_BLT_CNTL, 1), ctrl,
        pm4_pkt4_hdr(REG_A6XX_SP_A2D_OUTPUT_INFO, 1),
        A6XX_SP_A2D_OUTPUT_INFO_COLOR_FORMAT(fmt) | A6XX_SP_A2D_OUTPUT_INFO_MASK(15),
        pm4_pkt4_hdr(REG_A6XX_RB_A2D_PIXEL_CNTL, 1), 0,
    };
    const uint32_t target[] = {
        pm4_pkt4_hdr(REG_A6XX_RB_A2D_DEST_BUFFER_INFO, 4),
        A6XX_RB_A2D_DEST_BUFFER_INFO_COLOR_FORMAT(fmt) | A6XX_RB_A2D_DEST_BUFFER_INFO_COLOR_SWAP(swap),
        uint32_t(d.gpu_addr.va), 0, A6XX_RB_A2D_DEST_BUFFER_PITCH(d.stride_bytes),
    };
    const uint32_t rect[] = {
        pm4_pkt4_hdr(REG_A6XX_GRAS_A2D_DEST_TL, 2), 0,
        A6XX_GRAS_A2D_DEST_BR_X(d.width - 1) | A6XX_GRAS_A2D_DEST_BR_Y(d.height - 1),
    };
    const uint32_t finish[] = {
        pm4_pkt7_hdr(CP_EVENT_WRITE, 1), DEBUG_LABEL, idle,
        pm4_pkt4_hdr(REG_A6XX_RB_DBG_ECO_CNTL, 1), 0x04100000, // A640 normal and blit mode
        pm4_pkt7_hdr(CP_BLIT, 1), CP_BLIT_0_OP(BLIT_OP_SCALE), idle,
        pm4_pkt7_hdr(CP_EVENT_WRITE, 4), PC_CCU_FLUSH_COLOR_TS, scratch, 0, 0, idle,
    };
    const auto write = [&](const auto &...parts) {
        constexpr size_t bytes = (sizeof(parts) + ...);
        static_assert(bytes <= slot_bytes - 16);
        auto *p = ib_cpu.data() + slot_offset;
        ((std::memcpy(p, parts, sizeof(parts)), p += sizeof(parts)), ...);
        submit.buffer_count = 1;
        submit.buffers[0] = {ib.map.handle, va, bytes};
    };
    if (src) {
        const auto &s = src->descriptor;
        const uint32_t source[] = {
            pm4_pkt4_hdr(REG_A6XX_TPL1_A2D_SRC_TEXTURE_INFO, 5),
            A6XX_TPL1_A2D_SRC_TEXTURE_INFO_COLOR_FORMAT(fmt) | A6XX_TPL1_A2D_SRC_TEXTURE_INFO_UNK20 |
                A6XX_TPL1_A2D_SRC_TEXTURE_INFO_UNK22,
            A6XX_TPL1_A2D_SRC_TEXTURE_SIZE_WIDTH(s.width) | A6XX_TPL1_A2D_SRC_TEXTURE_SIZE_HEIGHT(s.height),
            uint32_t(s.gpu_addr.va), 0, A6XX_TPL1_A2D_SRC_TEXTURE_PITCH_PITCH(s.stride_bytes),
        };
        const uint32_t bounds[] = {
            pm4_pkt4_hdr(REG_A6XX_GRAS_A2D_SRC_XMIN, 4), 0, A6XX_GRAS_A2D_SRC_XMAX(s.width - 1),
            0, A6XX_GRAS_A2D_SRC_YMAX(s.height - 1),
        };
        write(begin, setup, source, target, bounds, rect, finish);
    } else {
        const auto &c = clear.rgba;
        const uint32_t solid[] = {pm4_pkt4_hdr(REG_A6XX_RB_A2D_CLEAR_COLOR_DW0, 4), c[0], c[1], c[2], c[3]};
        write(begin, rect, solid, setup, target, finish);
    }
    return NM_EMIT_OK;
}
} // namespace nm::a640

// Rust's #[repr(C)] records use NativeMetal's schema and NativeAdreno's wire
// types directly. No std::span, C++ container or exception crosses the ABI.
extern "C" bool nm_a640_supported(const nm::a640::Context *ctx) {
    return ctx && nm::a640::supported(*ctx);
}

extern "C" int32_t nm_a640_encode(const nm::a640::Context *context, const uint8_t *batch, size_t len,
                                  const nm::a640::Texture *src, const nm::a640::Texture *dst,
                                  const nm::a640::Mapping *ib, uint64_t offset, uint8_t *view,
                                  size_t capacity, NativeAdrenoAbiSubmit *out) {
    static_assert(sizeof(*context) == 96 && sizeof(*src) == 128 && sizeof(*ib) == 48);
    if (!out) return NM_EMIT_ERR_INVALID_ARGUMENT;
    if (!context || !batch || !dst || !ib || !view) {
        *out = {};
        return NM_EMIT_ERR_INVALID_ARGUMENT;
    }
    return nm::a640::emit_blit(*context, {batch, len}, src, *dst, *ib, offset, {view, capacity}, *out);
}
