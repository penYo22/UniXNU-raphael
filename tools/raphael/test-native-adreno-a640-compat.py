#!/usr/bin/env python3
"""Host-only contract test for the first Raphael NativeAdreno ABI v2 adapter.

This models the policy boundary between NativeAdreno ABI v2 and Raphael's
existing Sweet ABI1. It does not open IOKit, talk to a phone, or emit PM4.
"""

from __future__ import annotations

from dataclasses import dataclass
from typing import Dict, List, Tuple


PAGE = 0x1000
GEM_SIZE_MAX = 256 << 20
RAPHAEL_CHIP_ID = 0x06040001
RAPHAEL_GMEM_BYTES = 0x100000
NATIVE_DEVICE_CLIENT_IOVA = 1 << 0
NATIVE_DEVICE_CACHED_COHERENT = 1 << 1


class Unsupported(RuntimeError):
    pass


class Invalid(RuntimeError):
    pass


@dataclass(frozen=True)
class SweetDevice:
    """Facts read from SweetAdrenoABI, never guessed by the adapter."""

    va_start: int
    va_size: int
    next_handle: int = 1

    @property
    def va_end(self) -> int:
        return self.va_start + self.va_size


@dataclass
class Bo:
    native_handle: int
    sweet_handle: int
    bytes: int
    iova: int = 0
    mapped: bool = False
    submitted: bool = False


@dataclass(frozen=True)
class NativeMap:
    handle: int
    iova: int
    permissions: int
    writeback: int
    shareability: int
    reserved: int = 0


@dataclass(frozen=True)
class NativeSubmitBuffer:
    handle: int
    iova: int
    bytes: int


@dataclass(frozen=True)
class NativeSubmit:
    buffers: Tuple[NativeSubmitBuffer, ...]
    queue: int = 0
    wait_fence: int = 0
    scoped_import_count: int = 0


@dataclass(frozen=True)
class SweetSubmitCommand:
    sweet_handle: int
    offset: int
    bytes: int


class RaphaelNativeAdrenoA640Adapter:
    """Policy-only adapter for the existing single-ring Sweet driver."""

    def __init__(self, device: SweetDevice):
        self.device = device
        self.bos: Dict[int, Bo] = {}
        self.sweet_to_native: Dict[int, int] = {}
        self.next_native_handle = (1 << 32) + 1
        self.next_sweet_handle = device.next_handle

    def device_info(self) -> dict:
        # UBWC, bank-bit and coherent-WB values stay absent until the A6xx
        # resource contract supplies verified board data.
        return {
            "chip_id": RAPHAEL_CHIP_ID,
            "gmem_bytes": RAPHAEL_GMEM_BYTES,
            "va_start": self.device.va_start,
            "va_size": self.device.va_size,
            "ubwc_version": 0,
            # NativeAdrenoDeviceCachedCoherent is intentionally clear:
            # Raphael uses explicit BO_SYNC/cache maintenance.
            "flags": NATIVE_DEVICE_CLIENT_IOVA,
        }

    def bo_alloc(self, bytes_: int, align_log2: int = 12) -> int:
        if bytes_ <= 0 or bytes_ > GEM_SIZE_MAX or bytes_ % PAGE:
            raise Invalid("BoAlloc requires a positive 4 KiB multiple up to 256 MiB")
        if not 12 <= align_log2 <= 24:
            raise Invalid("BoAlloc alignment is outside the NativeAdreno ABI range")
        native = self.next_native_handle
        sweet = self.next_sweet_handle
        self.next_native_handle += 1
        self.next_sweet_handle += 1
        self.bos[native] = Bo(native, sweet, bytes_)
        self.sweet_to_native[sweet] = native
        return native

    def bo_alloc_v2(self, bytes_: int, align_log2: int = 12, contiguous: int = 0) -> int:
        if contiguous not in (0, 1) or not 12 <= align_log2 <= 24:
            raise Invalid("invalid BoAlloc options")
        if contiguous:
            raise Unsupported("Raphael has no verified contiguous physical BO allocator")
        if align_log2 != 12:
            raise Unsupported("Sweet GEM only guarantees 4 KiB alignment")
        return self.bo_alloc(bytes_, align_log2)

    def bo_map(self, request: NativeMap) -> int:
        bo = self._bo(request.handle)
        if request.reserved:
            raise Invalid("BoMap reserved must be zero for the base adapter")
        if request.iova % PAGE:
            raise Invalid("BoMap IOVA must be 4 KiB aligned")
        if request.permissions not in (1, 3):
            raise Invalid("BoMap requires read or read/write permission")
        if request.writeback not in (0, 1) or request.shareability not in (2, 3):
            raise Invalid("invalid cache mode")
        # Raphael's A640 path uses explicit cache maintenance and
        # non-cacheable outer-shareable GPU mappings. Never silently downgrade
        # NativeAdreno's writeback/inner-shareable mode.
        if request.writeback != 0 or request.shareability != 2:
            raise Unsupported("A640 adapter only accepts non-coherent outer-shareable mappings")
        if bo.mapped:
            raise Invalid("a Native BO may only be mapped once")
        if request.iova < self.device.va_start or request.iova + bo.bytes > self.device.va_end:
            raise Invalid("BoMap range is outside Raphael's GPU aperture")
        for other in self.bos.values():
            if other.mapped and not (
                request.iova + bo.bytes <= other.iova
                or other.iova + other.bytes <= request.iova
            ):
                raise Invalid("BoMap range overlaps another mapped BO")
        bo.iova = request.iova
        bo.mapped = True
        return request.iova

    def bo_cpu_map_token(self, native_handle: int) -> int:
        self._bo(native_handle)
        raise Unsupported("BoCpuMap needs a separate mapping token and lifetime tracking")

    def submit(self, request: NativeSubmit) -> List[SweetSubmitCommand]:
        if not 1 <= len(request.buffers) <= 128:
            raise Invalid("Submit must contain 1..128 command buffers")
        if request.queue != 0:
            raise Unsupported("Raphael has one Sweet ring; nonzero queues are not routable")
        if request.scoped_import_count:
            raise Unsupported("scoped host imports need ownership tracking")
        if request.wait_fence > 0xFFFFFFFF:
            raise Unsupported("Sweet fences are 32-bit sequence numbers")

        commands: List[SweetSubmitCommand] = []
        seen = set()
        for item in request.buffers:
            bo = self._bo(item.handle)
            if not bo.mapped:
                raise Invalid("Submit requires every BO to be mapped")
            if item.iova != bo.iova:
                raise Invalid("Submit IOVA does not match the mapped BO")
            if item.bytes <= 0 or item.bytes % 4 or item.bytes > bo.bytes:
                raise Invalid("Submit command length is outside the BO")
            if item.handle in seen:
                raise Invalid("duplicate BO handles are not accepted")
            seen.add(item.handle)
            bo.submitted = True
            commands.append(SweetSubmitCommand(bo.sweet_handle, 0, item.bytes))
        return commands

    def bo_import(self, address: int, bytes_: int) -> None:
        # Sweet ABI1 only has an IOSurface-specific import selector.
        del address, bytes_
        raise Unsupported("generic BoImport has no safe Sweet ABI1 equivalent")

    def bo_free(self, native_handle: int) -> None:
        bo = self._bo(native_handle)
        if bo.submitted:
            raise Unsupported("BoFree after submit needs fence-aware lifetime tracking")
        del self.sweet_to_native[bo.sweet_handle]
        del self.bos[native_handle]

    def submit_manifest(self) -> None:
        raise Unsupported("manifests need per-page ownership and cache generation tracking")

    def _bo(self, native_handle: int) -> Bo:
        try:
            return self.bos[native_handle]
        except KeyError as exc:
            raise Invalid("unknown NativeAdreno handle") from exc


def expect(exc_type, fn, message: str) -> None:
    try:
        fn()
    except exc_type:
        return
    raise AssertionError(message)


def main() -> None:
    adapter = RaphaelNativeAdrenoA640Adapter(
        SweetDevice(va_start=0x80000000, va_size=0x80000000)
    )
    info = adapter.device_info()
    assert info["chip_id"] == RAPHAEL_CHIP_ID
    assert info["ubwc_version"] == 0
    assert info["flags"] & NATIVE_DEVICE_CLIENT_IOVA
    assert not info["flags"] & NATIVE_DEVICE_CACHED_COHERENT

    # Prove that a 64-bit Native handle is not cast to a 32-bit Sweet handle.
    bo = adapter.bo_alloc_v2(PAGE * 4)
    assert bo > 0xFFFFFFFF
    record = adapter.bos[bo]
    adapter.bo_map(NativeMap(record.native_handle, 0x80010000, 1, 0, 2))
    expect(Unsupported, lambda: adapter.bo_cpu_map_token(bo), "ABI1 slots are not CPU map tokens")
    expect(Invalid, lambda: adapter.bo_map(NativeMap(bo, 0x80020000, 3, 0, 2)), "no remap")
    commands = adapter.submit(
        NativeSubmit((NativeSubmitBuffer(record.native_handle, 0x80010000, 16),))
    )
    assert commands == [SweetSubmitCommand(1, 0, 16)]
    expect(
        Unsupported,
        lambda: adapter.bo_alloc_v2(PAGE, 12, 1),
        "contiguous BOs must be refused until physical contiguity is proven",
    )
    freed = adapter.bo_alloc_v2(PAGE, 12, 0)
    expect(Invalid, lambda: adapter.bo_map(NativeMap(freed, 0x80020000, 5, 0, 2)), "unknown permission")
    expect(Invalid, lambda: adapter.bo_alloc_v2(GEM_SIZE_MAX + PAGE), "oversized BO")
    adapter.bo_free(freed)

    expect(
        Unsupported,
        lambda: adapter.bo_map(NativeMap(record.native_handle, 0x80020000, 1, 1, 3)),
        "writeback/inner-shareable must be rejected",
    )
    expect(
        Unsupported,
        lambda: adapter.submit(
            NativeSubmit((NativeSubmitBuffer(record.native_handle, 0x80010000, 16),), queue=1)
        ),
        "nonzero queue must be rejected",
    )
    expect(
        Unsupported,
        lambda: adapter.bo_import(0x100000, PAGE),
        "generic page import must be rejected",
    )
    expect(
        Unsupported,
        adapter.submit_manifest,
        "manifest must be rejected until ownership tracking exists",
    )
    expect(
        Invalid,
        lambda: adapter.submit(
            NativeSubmit((NativeSubmitBuffer(record.native_handle, 0x80011000, 16),))
        ),
        "caller-supplied IOVA must be checked",
    )
    print("native-adreno-a640-compat: PASS (host policy model; no device access)")


if __name__ == "__main__":
    main()
