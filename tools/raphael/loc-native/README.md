# Native QMI LOC single-session CLI

This tool provides a real Darwin command-line path through the existing Raphael
kernel `kern.sweet_loc_*` ABI. It does not implement GPSD, CoreLocation, an Apple
listener, a background daemon or Weather delivery. The original core/glue
and test files were copied from the protected old checkout;
[source-provenance.json](source-provenance.json) records their original absolute
paths, byte sizes and SHA-256. That historical record remains unchanged.
The current native parser requires LOC status format 2 with bounded engine,
satellite and rejection diagnostics. `source-current.json` pins the reviewed
current native files; both build paths verify it and the historical provenance.
The original protected checkout is unchanged. SLOC snapshot version 1 and strict
final-position/Start/Stop verification are retained. Deploy the matching kernel
and native binary together; the v2 CLI rejects the older kernel's v1 status.

## Default read-only operation

```sh
./loc-native
./loc-native --status
```

Root is required for the kernel status sysctl. The default path reads only
`kern.sweet_loc_status`, strictly parses it and prints non-coordinate fields. It
does not open the cooperative lock, create a file, open a port or write control.
On non-Darwin hosts the compiled CLI returns an ENOTSUP status error. Host tests
use an explicit test build flag to disable the real sysctl path, including when
run on macOS; that flag is absent from the iPhoneOS build.

## One explicit live session

The caller must first confirm the connected device and a fresh matching kernel
and boot UUID through its existing trusted route. Replace the placeholders with
those independently observed values. The output parent directory must already
exist and be private; use a new result filename for every invocation.

```sh
./loc-native --start 120 --out /private/var/root/loc-session-001.json \
  --expect-kernel EXPECTED_KERNEL_UUID --expect-boot EXPECTED_BOOT_UUID
```

The CLI accepts 1–300 seconds and only this explicit start mode. It checks the
expected identities before any file/lock or control, opens the new result with
`O_EXCL | O_NOFOLLOW` and mode 0600, verifies regular-file ownership/link count,
then opens the preserved Darwin cooperative lock/backend. It invokes the
`ln_run_session_with_abort()` exactly once. The audited backend rejects
a second START attempt; it records control attempt counts and raw status/snapshot
bytes in the private JSON without adding modem responses or coordinates.

SIGINT and SIGTERM only set a `sig_atomic_t` flag. The original controller sees
ECANCELED and performs its ownership-aware bounded cleanup; it does not call the
abort callback during cleanup. Acquisition observes the kernel's deadline;
controller observation is bounded by seconds+4, cleanup separately by 3.5 seconds
and finite poll caps. Sysctl callback latency and process scheduling remain
outside those cooperative budgets. Do not kill the process before cleanup and
receipt persistence. No automatic retry or restart is performed.

After the session the CLI rechecks identity, closes the backend and applies a
final cancellation/error publication gate. Signals are blocked during the final
gate and private result write; that gate is the cancellation linearization point.
A later signal cannot revoke a result already committed by that point. A failed
identity/close or cancellation suppresses the structured position even if the
core had verified it. The original acquisition errno and cleanup errno remain
separate; `cleanup_confirmed` alone does not mean a successful Stop ACK.

The CLI's stdout contains only outcome/errno/generation/attempt counts; it does
not print coordinates or the private result path. The private JSON includes
first/last status and the last raw SLOC snapshot as hex, which can contain real
location even when the structured `position` is null. Keep the file private.
Absent UTC or uncertainty stay null. The structured position is present only
when the controller verified a same-generation real satellite report, observed
successful Start and Stop ACKs, DONE/GNSS status and confirmed cleanup.

Writes handle EINTR and short writes, require complete JSON plus fsync and close,
and fail on write/fsync/close/stdout errors. An I/O failure or process interruption
can leave an incomplete or not-durably-written file. Accept a result only together
with process exit 0 and stdout `output_error=0`; an isolated JSON file is not a
proof of successful persistence or hardware authenticity. Existing outputs are
never overwritten or removed. The caller should record the binary/source hashes,
invocation, identity, timestamps and exit status independently.

The preserved lock excludes only cooperating callers. The integer control ABI
has no atomic generation-conditional Stop; unrelated root writers can still race
it. This tool never intentionally stops a known foreign generation. A single-fix
modem may reject a late Stop despite returning a position; the strict core then
fails verification and retains diagnostic raw packets. Do not weaken the ACK
criteria or promote that failure to CoreLocation success.

## Reproducible host verification

From the repository root on Linux/WSL or macOS:

```sh
python3 tools/raphael/loc-native/verify_host.py --sanitize
# A later run needs another exclusive output directory:
python3 tools/raphael/loc-native/verify_host.py --sanitize --output out/loc-native-host-002
```

Default output is `out/loc-native-host`, relative to the caller's working
directory. The suite reruns the preserved core tests after relocation with Clang
ASan/UBSan and an optimized `cc` build. The new synthetic CLI tests use the actual
core and accepted-kernel-ring fixture for parameters, UUIDs, active and late
signal cancellation, timeout cleanup, error precedence, second-START rejection,
private exclusive files, symlink refusal, partial/EINTR/ENOSPC/zero/oversized writes,
fsync/close failures, JSON bounds and coordinate suppression. Linux additionally
link-wraps `open` and `ln_darwin_open` so accidental default-mode writes/lock calls
terminate the test. No network, SSH, modem or device sysctl is used by host tests.
Their receipt explicitly remains synthetic and does not prove Darwin linking or
satellite acquisition. `cc` may be Apple Clang on macOS, rather than GCC.

## Actual iPhoneOS SDK build

On macOS with Xcode's real installed iPhoneOS SDK, from the repository root:

```sh
sh tools/raphael/loc-native/build.sh out/loc-native
```

The argument is the executable filename, relative to the caller's working
directory or absolute. Existing executable or `out/loc-native.build` directories
are refused. `build.sh` invokes `build_ios.py`, which uses `xcrun --sdk iphoneos`
to find the real SDK and compiler, compiles strict C11 for
`arm64-apple-ios18.0`, then ad-hoc signs and verifies the executable. It checks
MH_EXECUTE/arm64, the iOS 18 platform load command, the code signature, sole
libSystem dependency, explicit import allowlist and actual Darwin sysctl/time/
flock imports. The allowlist includes the exact Apple compiler/runtime helpers
`___chkstk_darwin` (stack probing), `___udivti3` (128-bit timebase division), and
`_bzero` (zero initialization), observed in the successfully linked SDK build of
run 48109220435. They do not add a library dependency. The production import
audit is tested with that run's exact 31-symbol output and rejects foreign imports
and missing required Darwin interfaces. No fake SDK, handwritten `stat` layout
or libSystem stub is used.

Logs (including failures), SDK/compiler details, imports and signature checks go
to `out/loc-native.build/`. A final `manifest.json` exists only when every check
passes and source hashes stayed unchanged. Failures produce `failure.json`
instead. The manifest records a real target build, not a device run; deployment,
permissions, actual sysctl operation, the modem fix and Apple delivery remain
separate hardware steps. The build never executes the iOS executable.
