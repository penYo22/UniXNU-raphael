// SPDX-License-Identifier: MIT
// Compile-time and host-runtime guard for the pinned NativeAdreno v2 wire ABI.

#include <cstddef>
#include <cstdint>
#include "native_adreno_abi_v2.h"

static_assert(NativeAdrenoAbiVersion == 2);
static_assert(NativeAdrenoMethodQuery == 1);
static_assert(NativeAdrenoMethodBoAlloc == 2);
static_assert(NativeAdrenoMethodBoMap == 3);
static_assert(NativeAdrenoMethodBoFree == 4);
static_assert(NativeAdrenoMethodSubmit == 5);
static_assert(NativeAdrenoMethodWaitFence == 6);
static_assert(NativeAdrenoMethodGetTimestamp == 7);
static_assert(NativeAdrenoMethodGetStatus == 8);
static_assert(NativeAdrenoMethodCreateQueue == 11);
static_assert(NativeAdrenoMethodCloseQueue == 12);
static_assert(NativeAdrenoMethodBoCpuMap == 13);
static_assert(NativeAdrenoMethodBoCpuUnmap == 14);
static_assert(NativeAdrenoMethodGetDeviceInfo == 15);
static_assert(NativeAdrenoMethodSubmitManifestFlex == 21);

static_assert(offsetof(NativeAdrenoAbiBoMap, handle) == 0);
static_assert(offsetof(NativeAdrenoAbiBoMap, iova) == 8);
static_assert(offsetof(NativeAdrenoAbiBoMap, permissions) == 16);
static_assert(offsetof(NativeAdrenoAbiBoMap, reserved) == 28);
static_assert(offsetof(NativeAdrenoAbiBoCpuMapReply, bytes) == 8);
static_assert(offsetof(NativeAdrenoAbiBoCpuUnmap, token) == 8);
static_assert(offsetof(NativeAdrenoAbiStatus, suspends) == 8);
static_assert(offsetof(NativeAdrenoAbiDeviceInfo, uche_trap_base) == 16);
static_assert(offsetof(NativeAdrenoAbiSubmit, buffers) == 32);
static_assert(offsetof(NativeAdrenoAbiSubmitScoped, buffers) == 32);
static_assert(offsetof(NativeAdrenoAbiSubmit, wait_fence) == 16);
static_assert(offsetof(NativeAdrenoAbiSubmitScoped, wait_timeout_ns) == 24);
static_assert(sizeof(NativeAdrenoAbiSubmitReply) == 8);
static_assert(offsetof(NativeAdrenoAbiWaitFence, timeout_ns) == 8);
static_assert(offsetof(NativeAdrenoAbiDeviceInfo, va_start) == 24);
static_assert(offsetof(NativeAdrenoAbiDeviceInfo, flags) == 56);

int main()
{
    NativeAdrenoAbiDeviceInfo info{};
    info.chip_id = 0x06040001;
    info.gmem_bytes = 0x00100000;
    info.va_start = 0x80000000;
    info.va_size = 0x80000000;
    info.ubwc_version = 0;
    info.flags = NativeAdrenoDeviceClientIova;
    if (info.chip_id != 0x06040001 || info.ubwc_version != 0 ||
        info.flags != NativeAdrenoDeviceClientIova) {
        return 1;
    }
    return 0;
}
