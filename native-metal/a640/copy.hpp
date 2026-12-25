#pragma once

#include <span>
#include "native_adreno_abi_v2.h"
#include <native_metal/command_batch.h>

namespace nm::a640 {

// Local records kept by the owner of successful v2 BoAlloc/BoMap calls, never
// reconstructed from a CommandBatch. A Metal token is not a kernel BO handle.
struct Mapping {
    NativeAdrenoAbiBoMap map;
    uint64_t bytes;
    uint64_t generation;
};
struct Texture {
    Mapping backing;
    NmResourceDescriptor descriptor;
};
struct Context {
    NativeAdrenoAbiParams params;
    NativeAdrenoAbiDeviceInfo device;
    uint64_t generation;
};

// A single full, unscaled linear texture copy on Sweet's default queue. The
// caller owns the immutable input, a free WC-mapped IB slot, and both texture
// leases. Apply the planner's cache actions and retire all three BOs by fence.
// The last 16 bytes of the slot are GPU timestamp scratch, not instructions.
inline constexpr uint32_t slot_bytes = 1024;
NmEmitStatus emit_copy(const Context &ctx, std::span<const uint8_t> batch,
                       const Texture &src, const Texture &dst, const Mapping &ib,
                       uint64_t slot_offset, std::span<uint8_t> ib_cpu,
                       NativeAdrenoAbiSubmit &submit);
} // namespace nm::a640
