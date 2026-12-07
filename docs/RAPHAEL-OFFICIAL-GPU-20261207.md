# Official GPU review on Raphael — 2026-12-07

## Revisions and implemented scope

The framework was refreshed to [`3014db88f04d6a4c8cb58220264a900eb068f51a`](https://github.com/UniXNU/UniXNU/commit/3014db88f04d6a4c8cb58220264a900eb068f51a). Its A740 pin moved from `a8a41de8c65c903887083ad7e02ef2b69ab8cbde` to [`fabdf173f4de125f4e5d09c961539658694e95f6`](https://github.com/UniXNU/Adreno740/commit/fabdf173f4de125f4e5d09c961539658694e95f6): seven commits and eleven changed files. [Compare the exact revisions](https://github.com/UniXNU/Adreno740/compare/a8a41de8c65c903887083ad7e02ef2b69ab8cbde...fabdf173f4de125f4e5d09c961539658694e95f6).

The incorporated `NativeAdrenoHandleIndex.h` is unchanged at the new A740 revision (SHA-256 `40c993b12300184b90e60d30717655c89b05e20c6298725d044dec742d7914da`). The GopFramebuffer pin remains `2bb3503f0d6206a14011abe5104448e82700f19d`, and AdrenoMetal remains `bfb49d4e7230e03898a51dea0d51c2ba79e69645`.

Patch 0303 still implements the retained IOSurface-pointer index and hardware-flush latch scheduling described in [the adaptation record](RAPHAEL-OFFICIAL-GPU-20261205.md). This refresh does not represent a full AdrenoMetal/metal2vulkan port. Baseline `054b31f3eb65ebb7fb0956a2a7866e567f718822` and the earlier candidate `e46967d1cc5e2b7eef133d4aaa0ddf75bff6b8c3` remain separate.

## New A740 behavior and A640 prerequisites

| Official update | Raphael assessment |
| --- | --- |
| Write-back inner-shareable RW imports | Unsupported. Upstream gates these on board I/O coherence, owned-coherent policy and non-compositor use. The A640 path uses noncacheable outer-shareable GPU PTEs, WC owned backing and explicit BO_SYNC; a CPU write-back alias proves no I/O coherence. |
| Cache maintenance outside the global lock | Requires a coordinated retirement protocol: retained mapping pins, ordered jobs, exclusion of every new submission across all VMs during maintenance, cancellation cleanup, bounded waits and completion publication after maintenance. The existing Sweet path has no equivalent jobs/maintenance pins/software-retirement worker. Unlocking BO_SYNC alone is unsafe. |
| Require-uncached BoMap probe | Requires capability negotiation and verified backing classification in the Sweet ABI. Upstream assumes 4 KiB CPU/kernel pages; Raphael has 16 KiB XNU pages and 4 KiB GPU pages. Its physical-page-number arithmetic cannot be copied unchanged. A rejected probe does not establish WB suitability. |
| Default cpu_tag mode 2 | Requires the matching frontend's complete access manifests, generation/seed tags, alias rules and cleaned subrange tracking. Sweet ABI1 carries none of this protocol. No maintenance is skipped. |
| Ring1 minimum slice, default 1200 us | Requires real two-ring preemption, priority routing and per-ring fence state. A640 presently uses one ring and refuses nonzero queue priorities. No artificial sleep is added. |
| sheng scheduler hook | The weak callback needs a matching scheduler implementation and an SM8150 topology policy. A weak symbol alone has no effect. The official method-attempt count is not a completion or FPS counter. |

These decisions preserve A640/GMUv2/SMMU programming, ABI1, BO_SYNC, cache modes, fence epochs, surface holds and expired-swap handling. The old `sampleWord` diagnostic already defaults off and is sampled every 64 audited submissions in both compared revisions; it is not a new performance change.

## Metal integration remains separate

The present branch installs a prebuilt frontend and an environment shim. It does not contain editable command-buffer monitor or worker implementations. Public historical source is available: Bergamota tag `bgmtl-20261025` resolves to `49ee5130d0e9e98c15e93ab3616258e2201b1955`, whose `gpu/metal` submodule pins Chlorophyll `787338fc7c297f54e2000bca02f4fa36f1154c5a`. This source uses a GCD serial completion queue, not the official Rust frontend's four fixed workers. It does not show the public command-buffer monitor pattern fixed upstream; any callback/status race fix must target its actual implementation.

Official Metal uses the ABI2 native-kernel interface, 64-bit fences, caller IOVAs and map/import tokens; Sweet ABI1 uses its existing MSM/GEM-compatible layouts and waits. The existing frontend build explicitly disables Vulkan drivers. It does not supply a Vulkan ICD for the official bridge. Setting a service environment variable does not translate these interfaces. The pinned bridge's Vulkan feature floor must be checked on a real A640 Turnip adapter; this audit does not prove that it passes or fails.

A complete source integration also needs the pinned metal2vulkan and patched Mesa/Turnip sources, the frontend builder, the matching display interface, and target SDK/toolchain inputs. Worker-start callbacks, interactive QoS and Mach policy propagation must be implemented at the actual worker creation paths. A monitor-lock claim requires inspecting the frontend actually loaded on the device.

## Real build and measurement evidence

The workflow records its exact source commit, patch inputs, dxb commit, staged build-script hash, Xcode/SDK/compiler identities, ath10k object hash, generated GPU-source hashes, available GPU-object hashes, and the built kernel's SHA-256. The ath10k cache includes Xcode, SDK build and target identity. Failure recompilation uses the tool's macOS 15 target instead of an unrelated macOS 26 override.

A host-method test or a diagnostic `-fsyntax-only` pass does not establish a successful kernel compile/link. An uploaded artifact can contain failure logs. Require the successful workflow/kernel step, a `kernel_built` provenance receipt for the expected commit/configuration, and matching kernel SHA-256 before image preparation. Kernel UUID is observation metadata and is insufficient to identify kernel bytes.

The initial macOS run [47809068597](https://github.com/penYo22/UniXNU-raphael/actions/runs/47809068597) stopped before kernel preparation: the test's `IOKit` shim directory collided with the replayed `iokit` source directory on a case-insensitive filesystem. The shim now lives in a separate `host-shim` include root. The corrected actual-method test passed under WSL Ubuntu with Clang AddressSanitizer/UndefinedBehaviorSanitizer; macOS and kernel compile/link verification remain separate requirements.

No hardware FPS improvement is claimed here. A valid baseline/candidate capture must keep scene, input sequence, display refresh, thermal state and duration comparable; bind every bounded read to the exact direct device route and fresh boot identity; and preserve raw samples. `scanout_latched` describes software-observed retirement, while a timer-vsync count does not prove unique panel presentations. The old trace ring cannot support invented cross-snapshot absolute frame times or complete percentiles. Boot-image preparation and any temporary boot require their own complete hash/identity chain and applicable authorization.
