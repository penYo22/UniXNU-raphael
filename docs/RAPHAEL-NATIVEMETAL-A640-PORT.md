# Raphael NativeMetal / Adreno 640 port assessment

Status: the existing Sweet user client now answers the NativeAdreno ABI v2
discovery probe, `QUERY`, and `GET_DEVICE_INFO` through the NTNL tunnel. BO
allocation, mapping, submission, fences, and the A640 shader backend are still
unimplemented; this is an ABI discovery milestone, not a rendering port. No
XNU kernel build or device test is claimed. This report is pinned to:

- NativeMetal `349bfcfeed21fd55cd4c430c852b0ff76539a725`
- Adreno740 `0bd6c5e4528833401bd635224862c3f111587866`
- AdrenoMetal `a28c12ee2abee7ad6297c43f54a2629a6c3c33d1`
- Raphael kernel overlay `0497e1f434e8b44c6b54dc5275837b56da5bdfbc`
- Same-SoC UniXNU-andromeda `0d5014b63f9b34b5b006e0453095843b030f7da1`

All source snapshots are under `work/native-metal-port-research/`.

## Finding

The current NativeMetal stack is an A740/A750 implementation, not a generic
Adreno frontend that can be enabled by adding an A640 chip ID. Its documented
pipeline is Objective-C++ Metal frontend → AIR-to-NIR → Rust metal-plan →
A740 PM4 emitter → XNU Adreno backend. The resource contract names A740/A750
chip IDs, A740 GMEM and UBWC 4.0 properties. The frontend has extensive
A740-specific descriptor, shader, texture-layout, VSC and register behavior.

Raphael identifies as Adreno 640 (`0x06040001`) and already has an operating
GMUv2/A6xx kernel path with a single ring, 4 KiB GPU page tables, a custom
Sweet/DRM-MSM-style user-client ABI and explicit cache maintenance. The
NativeAdreno ABI v2 backend instead expects its own versioned query, BO
allocation/map/import, queue, submit-manifest and fence methods. Reusing
NativeMetal's Rust XNU transport against the current Sweet service would fail
at the interface boundary.

The A740 PM4 emitter and A640's PM4 command processor are also not interchangeable.
The A640 front end needs an A6xx shader compiler/emitter path and verified
A640 packet, descriptor, texture-layout and cache rules. A740 UBWC 4.0 and
two-ring scheduling assumptions must remain disabled until independently
implemented and proven for A640.

## First host-only compatibility milestone

`tools/raphael/test-native-adreno-a640-compat.py` models the narrow adapter
that can sit above the existing Sweet ABI without changing the working A640
driver:

| NativeAdreno v2 operation | Raphael adapter policy |
| --- | --- |
| `BoAlloc` | Allocate a local Native handle backed by a Sweet GEM handle; handles are never cast between ABIs. |
| `BoMap` | Translate to Sweet `SET_IOVA`; require 4 KiB alignment, client aperture bounds, GPU read permission, non-writeback and outer-shareable mappings. |
| `Submit` | Translate each mapped IB to a Sweet submit command on the single ring; verify the caller IOVA and reject nonzero queue IDs and 64-bit fences. |
| `BoCpuMap` | Return a Sweet `clientMemoryForType` selector token, never a pointer. |
| `BoImport` | Reject generic caller-page imports; Sweet ABI1 has only the IOSurface-specific import path. |
| `SubmitManifest` | Reject until per-page ownership and cache-generation tracking exists. |
| `DeviceInfo` | Report A640 and the existing aperture; advertise no UBWC capability until an A6xx resource contract supplies verified values. |

The model is a contract test, not a kernel implementation. It catches the
unsafe shortcuts that would otherwise make the A740 frontend appear to work:
handle truncation, silent cache-mode downgrades, queue collapse, unchecked
caller IOVAs and arbitrary-page imports. Run it with:

```text
python tools/raphael/test-native-adreno-a640-compat.py
```

Patch `0306-raphael-native-adreno-v2-query.patch` adds the probe and the two
read-only methods to the existing `SweetAdrenoUserClient` entry point. It
accepts the tunnel through any already-admitted selector, leaves the legacy
Sweet ABI1 dispatch unchanged, and rejects other v2 methods. The ABI query
reports the existing A640 aperture and BO limit; device info reports only the
known chip, GMEM, and IOVA facts, with unsupported cache and UBWC facts zeroed.

Patch `0307-raphael-native-adreno-v2-bo-bridge.patch` adds `BoAlloc`,
`BoMap`, and `BoFree`. It keeps NativeAdreno handles in a separate 64-bit table
and routes the operations through the existing Sweet GEM and SMMU helpers.
Only 4 KiB alignment, non-contiguous allocations, non-writeback mappings, and
outer-shareable mappings are accepted.

The pinned NativeAdreno v2 wire header is mirrored at
`xnu/gpu-abi/native_adreno_abi_v2.h` from UniXNU/Adreno740
`0bd6c5e4528833401bd635224862c3f111587866` (MIT). Its fixed sizes, selector
numbers and A640 `DeviceInfo` representation are compile-checked by
`tools/raphael/test-native-adreno-abi-v2-layout.cpp`. The XNU workflow applies
patch 0306 with the kernel source, but the standalone NativeMetal host workflow
does not compile XNU. Passing these host checks does not establish that the
NativeMetal backend can render on A640.

## Same-SoC source

The latest inspected `UniXNU-andromeda` targets the Mi Mix 3 5G (SM8150 /
Adreno 640), so its board-specific kernel bring-up and display work can inform
Raphael. Its `0200-andromeda-mtl.patch` is a port of the older ios-flame
`SweetMetal2` / Turnip path. Its project status says the Metal user client was
host-tested but not kernel-built, while later notes describe SpringBoard using
the Turnip-backed plugin. Either way, this is not the current UniXNU NativeMetal
AIR-to-NIR/A740 backend and does not supply a finished NativeMetal A640 port.

## Port sequence

1. Keep the existing A640 GPU initialization, SMMU and ring driver. Extend the
   0307 BO bridge with validated submit and fence operations over the existing
   A640 implementation. Preserve the
   current ABI for existing clients.
2. Build an A6xx backend and PM4 emitter using an exact pinned Mesa/Freedreno
   revision. Initially support only a small, explicit format and render
   feature set; reject unsupported methods instead of reporting A740
   capabilities.
3. Add an A640 resource contract: chip ID, address widths, GMEM, cache
   coherency, texture layout, formats and shader features. Do not inherit A740
   defaults for unknown chips.
4. Reuse the chip-independent NativeMetal frontend only after its backend and
   AIR-to-IR3 compiler output can be selected for A6xx. Build and run the
   upstream host tests plus new A6xx packet/compiler tests.
5. Treat integration with iOS clients and compositor as separate milestones.
   A successful compile or a device query is not evidence of rendering.

The first code milestone is the kernel ABI v2 compatibility service, followed
by a minimal A6xx shader/PM4 path. Implementing only the ABI or only adding
`0x06040001` to the front end would create a device that advertises support
without being able to render.

## Local build check

Ubuntu is installed and starts under WSL2. The earlier “Ubuntu is not
registered” conclusion was an environment-detection error and is superseded.
The verified WSL toolchain is:

```text
Ubuntu 2 / WSL2
/usr/bin/g++ /usr/bin/clang++ /usr/bin/cmake /usr/bin/python3
```

The host-only checks completed on December 15, 2026:

```text
native-adreno-a640-compat: PASS (host policy model; no device access)
PASS: compiler_shim_test (ASan/UBSan clean)
PM4_A740_PASS
test_air_v6_unit (non-Mesa subset): failures=0
```

`PM4_A740_PASS` is the existing NativeMetal A740 host emitter suite, including
ASan/UBSan. The `air-to-nir` host build compiled the parser, metadata reader,
AIR frontend, non-Mesa backend stub, C ABI and cache sources with
`-Wall -Wextra -Werror` plus sanitizers; its three non-Mesa unit groups passed.

The full Mesa-backed AIR-to-NIR run remains blocked by missing host inputs:
there is no pinned Mesa build or `boundary.metallib`/`tier1_suite.metallib`
corpus in the current workspace. The Objective-C++ Metal target also requires
Apple SDK/frameworks and cannot be built as a Linux host binary. These limits
do not change the A640 conclusion: the available A740 compiler/emitter output
is a host validation result, not an A640 port.

The dedicated `.github/workflows/native-metal-host.yml` workflow builds the
reviewed NativeMetal revision above on Ubuntu and runs the compiler-shim suite,
the complete A740 PM4 host suite, the Rust workspace tests, and the Raphael
A640 ABI policy model. It does not run the full Mesa-backed AIR-to-NIR corpus
or link the Apple Objective-C++ Metal frontend, and it does not test a device.
The separate XNU workflow is not a NativeMetal build.

No NativeMetal shader or PM4 source from the research snapshots was copied into
the Raphael kernel overlay. No phone was connected, rebooted or tested.
