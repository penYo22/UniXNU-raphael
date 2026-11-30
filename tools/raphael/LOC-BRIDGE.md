# Raphael LOC modem bridge

This module adds an on-demand QMI LOC v2 client to the Raphael QRTR owner thread. It discovers service 16, version 2, instance 0 at its current node and port; node 0 is valid. No port is fixed across boots. The module starts no session and sends no location request at boot or when its status is read.

The implemented path is a real modem session, not an iOS `locationd` provider. It does not inject coordinates, change authorization, or connect Weather or widgets to a new position source. A service announcement alone does not prove a GNSS fix.

## Root control and capture

These local sysctls require root:

| Sysctl | Behavior |
| --- | --- |
| `kern.sweet_loc_control` | Integer control: `0` queues Stop; `1..300` queues one session with that overall timeout in seconds. A concurrent active or pending session returns `EBUSY`. Default is off. |
| `kern.sweet_loc_status` | Read-only state, generation, session, endpoint, acknowledgement/error flags and ring counters. Reading requests no position. |
| `kern.sweet_loc_packets` | Read-only, non-destructive SLOC v1 binary snapshot of validated received modem packets. Contains location data. |

The wire sequence is Register Events (`0x0021`, position-report mask), Start (`0x0022`, single recurrence with intermediate reports disabled), then Stop (`0x0023`). Start sets session ID TLV `0x01`, recurrence TLV `0x10=2`, and intermediate-report TLV `0x12=2`; it does not set an accuracy preference. These fields match the LOC Start schema; `0x12` is not an accuracy setting. Start is sent only after a successful Register response. A matching Position Report indication (`0x0024`) is accepted only from that session's discovered endpoint after Start was sent. A final report arriving before the Start response is retained, but cannot establish success unless Start is accepted. Stop is still attempted after a final result or timeout if Start was sent.

The receive ring captures the actual responses for those three commands and actual position indications, with endpoint, generation, session, sequence and monotonic receipt time. It does not synthesize coordinates or reconstruct packets. The ring keeps eight packets of at most 4096 bytes each and reports overwritten records. Transport loss clears the ring and invalidates the previous result; sessions never resume automatically.

QRTR sends and closes use the nonblocking owner operations. Backpressure retries leave transaction IDs unchanged. Discovery has a five-second budget within the overall session timeout; a late service announcement cannot extend either deadline. Stop retries and its response share a single three-second cleanup budget. A channel close or replacement disables LOC until a full link stop and bring-up; the send path rechecks that restriction under the GLINK lock. No control sysctl performs QRTR work itself.

## Local client

The client and the adjacent decoder must be available on the Darwin device with Python 3. They have not been installed by the host tests. Run the following from their directory; each capture requires a new output directory:

```sh
# Read-only status: does not start positioning.
sudo python3 ./loc-bridge.py

# Explicitly request one real session, bounded to 60 seconds plus Stop cleanup.
sudo python3 ./loc-bridge.py --start 60 --out /private/var/root/loc-capture-001

# Offline snapshot replay: never contacts a modem or verifies live hardware.
python3 ./loc-bridge.py --replay /path/to/capture/snapshot-0000.sloc
```

The client uses local `sysctlbyname` calls, with no SSH or subprocess transport. Output directories are 0700; raw packets, snapshots and the result are 0600. Console output excludes coordinates. Raw artifacts still contain the real location data and should remain private.

A live run waits for the expected new generation before reading results, deduplicates records by `(generation, sequence)`, and checks snapshot/status endpoint and session consistency. `gnss_fix_verified=true` requires a valid satellite-backed position report, observed successful Start and Stop responses, and the same generation ending in `DONE` with the matching acknowledgement flags. Missing evidence produces no positive verification. Offline replay always reports `gnss_fix_verified=false` even when a sample contains a valid satellite-backed position.

The client holds `/var/run/sweet-loc.lock` throughout an explicit run and cleanup. The file is opened with `O_NOFOLLOW` where available, checked as a regular file owned by root, set to 0600, and locked with nonblocking exclusive `flock`. Use this client exclusively while it owns the session. It attempts Stop in cleanup after checking ownership and waits for owner cleanup to finish. The integer sysctl ABI has no atomic compare-and-stop: another root program bypassing the lock can still race the final generation check and Stop write.

A single-fix modem may finish its session before the explicit Stop reaches it and reject Stop as an absent session. This intentionally fails the strict acknowledgement criterion even if a position was captured. Inspect the retained packets and `stop_error`; such a result is a possible verification false negative, not evidence that the position was fabricated or that iOS positioning works. Other QMI errors and timeouts remain failures.

## Validation scope

Run the host-only suite from the repository root:

```sh
python3 tools/raphael/test-loc-bridge.py
python3 tools/raphael/test-loc-transport.py
```

The bridge suite currently passes 12 tests, including compilation and execution of 18 groups of C protocol/wrapper assertions with `-Wall -Wextra -Werror`, AddressSanitizer and UndefinedBehaviorSanitizer. It checks root enforcement, size queries, default-off behavior, dynamic endpoints, ACK ordering, malformed packets, early final reports, deadlines including late discovery, bounded Stop, ring wrap/drop counters, transport invalidation, generation ownership, private artifacts and stage/patch application. Stage checks compare the staged LOC, Wi-Fi and QRTR files byte for byte with their source files. The separate transport suite compiles the production nonblocking send/close functions and passes 21 host cases, including channel replacement, queue and allocation backpressure, intent selection, packet padding and local close despite send failure.

These results compile the production wrapper against host XNU API stubs. They are not a full XNU target build or hardware test. This change has not itself been installed, started on a modem, or accepted by an iOS provider. Weather, widget location, and a real GNSS fix still require separate device validation.
