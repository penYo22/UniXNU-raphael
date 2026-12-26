# Raphael NativeMetal / Adreno 640 port assessment

Status: the Sweet user client handles the NTNL probe, `QUERY`, `GET_DEVICE_INFO`,
`GetStatus`, `GetTimestamp`, `CreateQueue`, `CloseQueue`, `BoAlloc`, `BoMap`,
`BoCpuMap`, `BoCpuUnmap` and `BoFree`. The offline 0310 candidate adds
single-ring `Submit`, `WaitFence` and deferred Native mapping reclaim. Patch
0311 protects direct scanout and adds A640 state for the optional 2D copy.
The `native-metal/a640` candidate opens a dedicated Sweet connection and
owns three buffers for full linear texture copies and clears. The host replay
exercises NativeMetal planning, A6xx PM4, NativeAdreno v2 and modeled pixel
readback. Apple Metal frontend integration, imports, manifests, shaders and
3D rendering are still missing. No device test is claimed.
The original host-build and research revisions are:

- NativeMetal `349bfcfeed21fd55cd4c430c852b0ff76539a725`
- Adreno740 `0bd6c5e4528833401bd635224862c3f111587866`
- AdrenoMetal `a28c12ee2abee7ad6297c43f54a2629a6c3c33d1`
- Raphael kernel overlay `0497e1f434e8b44c6b54dc5275837b56da5bdfbc`
- Same-SoC UniXNU-andromeda `0d5014b63f9b34b5b006e0453095843b030f7da1`

## Upstream and CI audit (2026-12-25)

The [GPU porting guide](https://github.com/UniXNU/UniXNU/blob/4a9aab78c1f42c1819ad8e994da7743e4ad1e14a/docs/zh/porting/gpu.md)
and [progress notes](https://github.com/UniXNU/LLM-Docs/tree/90f1a318c1b2115baa73c440e25f8c87bf5b1868/native-metal)
describe sheng's A740, separate client address spaces and Method 21. Sweet
shares one GPU address space. Isolating handle lookups does not isolate GPU VAs.
The [current ABI header](https://github.com/UniXNU/Adreno740/blob/7bc4d61ca41cdddf92ccec11bf615130bfa6e591/NativeAdrenoABI.h)
matches the local ABI v2 mirror byte for byte. Its `NativeAdrenoUserClient.cpp`
publishes an unmapped allocation, accepts one map with explicit permissions,
and retires ownership on free. The NTNL request is two 32-bit words followed
by the method's exact input; the output has no tunnel header.

The [upstream backend](https://github.com/UniXNU/NativeMetal/blob/13fdbead63070f54d7f0a95dfbbac80874fc1c81/rust/backend-xnu-adreno/src/lib.rs#L621)
rejects chips outside its [A740/A750 resource contract](https://github.com/UniXNU/NativeMetal/blob/13fdbead63070f54d7f0a95dfbbac80874fc1c81/schema/rust/src/resource.rs#L8).
It expects an accelerator service opened with type `0x4147`; Raphael publishes
`SweetAdreno630`. Answering NTNL on Sweet does not register a Metal accelerator.

XNU run `51723061644` (aa42bdb) failed the 16 KiB user-client size assertions.
Run `51739209796` (31141dd) built the kernel after moving the handle table to
the heap; host run `51739209873` also passed. Those runs predate the mapping
and lifetime fixes below.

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
allocation/map/import, queue, submit-manifest and fence methods. The blit
session uses the upstream Rust transport trait with Sweet's own service name
and open type. It does not instantiate the upstream A740/A750 backend.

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
| `BoMap` | Reserve the exact 4 KiB-aligned range once, with read-only or read/write permissions, non-writeback and outer-shareable. |
| `Submit` | 0310 candidate: allow several IB ranges in a single BO, validate every range before submission, reject import entries. |
| `CreateQueue`, `CloseQueue` | Per-connection logical IDs 65–127; default queue 0 cannot be closed. The A640 has one ring. |
| `BoCpuMap`, `BoCpuUnmap` | Use a leased 32-bit token, separate from both the GEM slot and the Native handle. |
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
`BoMap`, and `BoFree`. A 64-bit generation and slot identify a Native BO in
the existing heap GEM array. The GPU lock protects publication, lookup, mapping
and release. ABI1 lookup skips Native slots. A 4 KiB request may have a 16 KiB
CPU allocation, but only the requested bytes are mapped. The XNU preflight runs
`python3 tools/raphael/test-official-gpu.py --compiler clang++ --sanitize` to
exercise the replayed dispatch, GEM methods and IOVA free list with simulated
memory descriptors and PTE writes, including failed map rollback and slot reuse.

Patch `0308` adds queue lifetime, `GetStatus` and `GetTimestamp`. The counters
are global because Sweet shares a GPU address space. Faults remain observable
after device loss. The 19.2 MHz GMU counter handles low-word rollover. Device
info now uses the same UCHE trap address as `gpu_cp_hw_init`. No priority,
preemption, status page or extra hardware ring is advertised. Before enabling
submission, `CloseQueue` must also check for outstanding work on that queue.

Patch `0309` adds CPU views for owned BOs. `BoCpuMap` may precede or follow
`BoMap`. It reports the requested bytes; the backing descriptor is zeroed out
to the CPU page boundary. A second lease shares the token. Unmap the IOKit
view before `BoCpuUnmap`: XNU looks up the same descriptor on both paths.
The last lease retires the token. `BoFree` returns busy with live leases.
The replay test uses the driver's actual parameter switch and descriptor
lookup with simulated register reads and reference-counted descriptors.

Patch `0310` is an offline candidate based on `a16a71d`. Method 5 takes either
fixed-size wire record and at most 128 IBs; no scoped imports. The backend's
PM4 ring can reuse a handle with 64-byte-aligned offsets. Validate the byte
range in the logical mapping, not in the rounded CPU allocation. Method 6
checks exact per-connection CP tickets against the recovery epoch and repeats
the check after sleeping. A dependency wait also rechecks the target queue
generation. Do not evict a pending ticket or close a busy queue. Without a
resource manifest, defer freeing mapped Native BOs until the connection drains.

The CP still writes a nonzero 32-bit sequence. A wrap counter shared by all
ring producers supplies the high word of the Native ticket; ABI1 and display
consumers keep the low word. Each connection retains 128 recent jobs plus
128 ranges of consecutive retired tickets. A foreign submission, reset or
wrap splits a range. Older disjoint ranges can expire and then fail closed.

On one connection, an ABI1 mapping prevents Native submission, and pending
Native work blocks new ABI1 mappings. NativeMetal's `resolved_imports` list
in `backend-xnu-adreno` filters on `bo.is_imported`; it cannot prove that an
owned BO is unused. The close path waits once for the connection's last
Native ticket, including mappings not explicitly listed as IBs.

Each Native mapping reserves a typed reclaim record before it can be published.
The GEM array uses the typed array allocator because it holds kernel pointers.
After a two-second close timeout, the GPU lock protects transfer of the mapping,
descriptor reference, ticket and epoch to a device queue. No client pointer
or allocation is needed after close. A serialized XNU thread call can retire
the mapping after completion or a successful reset even if PM is disabled.
Device loss blocks reclaim even when recovery already advanced the epoch and
wrote the completion word. A permanently lost device keeps its pages pinned.

Each pass examines up to 16 records and clears at most 4 MiB of GPU mappings.
The full address range remains reserved through the last successful SMMU TLB
sync. A failed sync during Native map rollback or free also defers reuse.
Descriptor references are released outside the GPU lock by the worker. ABI1
has its existing retention policy. Neither path establishes per-client isolation.

The host test replays the driver's PM4 ring writer, fence check, fault handling,
unmap and reclaim callback with simulated registers, PTEs, thread scheduling,
completion and recovery. It checks the 17 dwords of a two-IB submission across
the end of the ring, reverse-order client closes at CP wrap, TLB sync failure
and retry, and partial unmap with the whole IOVA still reserved. It does not
execute the IBs. Sweet still shares GPU addresses between clients;
range checks cannot validate indirect resource references or A6xx commands.
Keep this candidate separate from device builds pending isolation and command
validation.

## 0311: direct scanout and the optional framebuffer copy

`sweetfb_scanout=1` directly maps the surface for the display. It takes priority
over `sweetfb_scancopy=2` and must not inherit its same-ring gate bypass. A
swap carries the recovery epoch through both the pending and late-present
slots. A successful GPU restart publishes a new epoch; a failed restart cannot
authorize reuse. Raphael rechecks the latest draw before cache maintenance and
before handing the surface to the display. The old 800 × 20 µs wait could
expire and still present a partial frame. A refused direct scan also rechecks
before the generic CPU fallback reads the source. Wrapped memory includes its
first-page offset in the display IOVA and in the mapped-length check.

The optional low-pool copy uses Mesa `85fda3b36405bcaea8bffc64aa4f2651dc90770d`
(`freedreno_devices.py`, `fd6_blitter.cc`, `fd6_emit.h` and `fd6_emit.cc`).
Both boards have two CCUs. A640 uses `RM6_BLIT2DSCALE`, RGBA8 control
`0x00f03000` without LINEAR_YUV and `RB_DBG_ECO_CNTL=0x04100000` throughout;
A630 keeps the previous packets. Each of 16 command slots has a CP ticket
and epoch. The framebuffer keeps one outstanding copy, holds its source and
does not hand its destination to the CPU or display before retirement. After
one second the frame expires and polling slows until completion or a successful
reset. A busy GPU mutex, sleeping device or full ring does not cause the
display copy to wait for room or wake the GPU. The initial pool mapping is
still synchronous. Failure to install the swap timer disables asynchronous copies.

`test-official-gpu.py` replays the actual direct and copy presentation methods,
injecting draws during mapping and cache maintenance. It checks 1,296 startup
combinations, packet fields, slot reuse across CP wrap, active source holds,
reset and loss. `test-fb-deadlines.py` exercises the separate CPU fallback and
vsync handoff. These tests simulate completion and the display. The global
fence is conservative and is not a per-surface producer fence: it can defer
an unrelated frame, and cannot cover a producer that starts after the last
check. This does not establish the cause of the earlier black blocks.

The pinned NativeAdreno v2 wire header is mirrored at
`xnu/gpu-abi/native_adreno_abi_v2.h` from UniXNU/Adreno740
`0bd6c5e4528833401bd635224862c3f111587866` (MIT). Its fixed sizes, selector
numbers and A640 `DeviceInfo` representation are compile-checked by
`tools/raphael/test-native-adreno-abi-v2-layout.cpp`. The XNU workflow applies
the selected patch series with the kernel source, but the standalone NativeMetal host workflow
does not compile XNU. Passing these host checks does not establish that the
NativeMetal backend can render on A640.

## NativeMetal A640 copy backend (offline)

The C++20 [encoder](../native-metal/a640/copy.cpp) consumes the unmodified
NativeMetal `CommandBatch` schema from `13fdbead63070f54d7f0a95dfbbac80874fc1c81`.
It uses the pinned Mesa generated register fields and PM4 headers, not the
A740 emitter. The session passes the chip ID from the validated A640 device
query to the Rust planner. Only full, one-level, linear RGBA8 or BGRA8 UNORM
surfaces are supported. One submission accepts exactly one of these operations:

- `BlitCopyTexture` (24): identical formats and dimensions, no rotation.
  Pitches may differ. Both dependencies are in relocations (read, write),
  not the command resource slice.
- `BlitClearTexture` (25): one writable destination, four raw RGBA channels
  in `[0, 255]`. Wider channel values are rejected, not truncated.
- `BeginPass` + `EndPass` (1, 2): one unsplittable, single-sample Sysmem
  color attachment with Clear + Store and a read/write relocation. No draws,
  arrays, resolves, extra attachments, depth, stencil or subrectangles. The
  encoder matches the complete attachment and pass against the registered
  texture. Float channels use the upstream UNORM8 rule: NaN and nonpositive
  values become zero, values at or above one become 255, others round to the
  nearest byte with halfway values rounded up.

Both clears use A6xx solid-color `CP_BLIT` without a source texture. The four
color registers are in logical RGBA order. Linear BGRA uses destination swap
`WXYZ`; RGBA and byte-preserving copies use `WZYX`. A clear-only render pass
therefore uses the 2D engine and does not establish a working 3D pipeline.

The session supplies independent records for live owned mappings. The encoder
checks the ABI v2 query, actual A640 ID, address widths and aperture, GMEM,
cache policy, resource generation, full descriptors, CRC, pitches, ranges,
permissions and BO separation before touching command memory. It never treats
a Metal token as a Native handle. A 1 KiB slot ends with 16 bytes reserved for
the CCU timestamp; the kernel receives only the instruction bytes. There is no
support for host imports, UBWC, texture views, nested IBs, metadata or draws.

The Rust [CopySession](../native-metal/a640/lib.rs) opens a dedicated
[`SweetAdreno630` type-0 connection](../native-metal/a640/sweet.rs) as specified
by [SweetAdrenoABI.h](../xnu/gpu-abi/sweet_adreno_abi.h). It probes NTNL on
selector 0 and checks the encoder's device contract before allocation. This
does not advertise an AGX service or change the upstream chip predicate.

The [owner](../native-metal/a640/owned.rs) allocates an RO source, RW destination
and RW command BO (for timestamp scratch), including three WC CPU views. The
allocator tries up to 32 descending addresses on `BoMap` reservation conflicts
only. This is a bounded search, not per-client VA isolation. CPU views can be
larger than the requested BO; accesses stop at the logical size. Partial setup
unwinds in reverse. User unmap precedes token return and free. An uncertain
lease or failed teardown leaves the affected BO for connection close; the
client does not guess a token or issue further frees for that BO.

`CopySession::open(format, width, height, src_stride, dst_stride)` freezes a
reusable copy plan. `submit(&packed_input)` uploads tightly packed rows and
returns a ticket. Alternatively `clear(Clear::Texture([7, 139, 253, 0]))` or
`clear(Clear::RenderPass([0.25, 0.5, 0.75, 1.0]))` freezes a destination-only
plan and keeps its lease through completion or connection close. Only the
pass requires making the destination GPU-visible before submission. All three
operations use `finish(timeout_ns, &mut packed_output)`, which waits
before copying back active pixels. WC mappings use ARM barriers at submit and
completion. A timeout is retryable and leaves the output untouched. The
[queue](../native-metal/a640/queue.rs) blocks both further uploads and command
writes until the full ticket retires. A missing, truncated, non-increasing or
zero-low-word receipt requires dropping the session. Pending or ambiguous work
uses 0310's connection drain and deferred reclaim rather than `BoFree`.

Reproduce with the checkout above, Rust 2024 (`RUSTC` defaults to `rustc`),
Clang and Python on Linux. The script builds three local Rust crates directly,
without Cargo or a registry. Without `--native-metal` the original XNU preflight
remains independent of the checkout and of Rust.

```sh
python3 tools/raphael/test-official-gpu.py --compiler clang++ --sanitize --native-metal ../NativeMetal
python3 tools/raphael/test-fb-deadlines.py
python3 tools/raphael/test-native-adreno-a640-compat.py
```

The test freezes genuine Rust plans for 32×16 RGBA8 and 1080×2340 BGRA8,
checks the planner's cache actions, and runs the C++ encoder and Rust queue
through an in-process transport that calls Sweet's replayed `externalMethod`.
It checks PM4 and ring addresses, busy handles, truncated replies, deferred
reclaim of all three BOs, and byte equality with the kernel 2D copy at matching
addresses. A second [IOKit fixture](../tools/raphael/test-a640-sweet.hpp)
links the real Sweet transport to host IOKit symbols. It decodes the IB addressed
by the ring and models row copies from its registers. Sixteen cases cover two
different packed inputs, real low-word wrap, stale and truncated receipts,
reservation collisions, invalid replies, mapping and teardown failures, and
dropping a pending job. Seven further cases model solid fills and alternate
them with copies. They cover 32×16 RGBA, 1080×2340 BGRA, 1×1, 16384×1 and
1×16384, transparency, non-finite floats, padding, source preservation,
timeouts and lost or stale clear receipts. Equivalent direct and pass colors
must produce identical IBs. CRC-correct mutations of addresses, permissions,
attachments and commands (including an inserted draw) must leave the whole
command BO untouched. C/C++ runs with ASan/UBSan; Rust uses debug checks.
This models pixels in CPU memory, not actual CP execution. Apple linking,
ARM barriers, real IOKit and hardware coherency have not been verified. The
Apple Metal frontend and existing NativeMetal host workflow do not link it.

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
   queue and BO bridge with validated submit and fence operations over the
   existing A640 implementation. Preserve the current ABI for existing clients.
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

The copy and clear paths exercise part of steps 1–3. They do not justify changing
the upstream supported-chip predicate or advertising a working renderer.

## iOS 18 arm64 development artifacts

The `codex/a640-ios18-build` XNU workflow also builds `libRaphaelA640.dylib`,
its [C header](../native-metal/a640/a640.h) and an independently linked
`raphael-a640-check` consumer. Build on macOS with Xcode 16.2, Rust 1.93.1
and the `aarch64-apple-ios` standard library:

```sh
bash native-metal/a640/build-ios.sh ../NativeMetal a640-out
```

The script uses the pinned `13fdbead` checkout, iPhoneOS SDK and real ARM64
barriers. The text stub declares eight imports from the system IOKit framework;
it contains no code. The CLI links the encoder and Rust library directly. On
Raphael, dyld rejected the original `@rpath` dependency before `main` when
launched outside an app bundle. The standalone CLI needs no adjacent dylib.
The WSL rebuild on kernel `4888936e-c046-382f-b564-facb5ea7894b` passed
`--check-pixels`: all three BGRA8 operations matched the expected readback,
and completed submissions advanced from 121 to 124 with no GPU recoveries.
CI verifies ad hoc signatures, architecture, target, imports and exports without
executing the iOS files. The host replay separately calls the same C consumer
with the simulated IOKit symbols. The library is a standalone linear blit
backend, not a system Metal plugin. Packaging the kernel in `boot.img` does
not install the user-space binaries into the root filesystem.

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
