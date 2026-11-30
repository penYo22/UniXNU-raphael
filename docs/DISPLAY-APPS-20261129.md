# Display and application follow-up, 2026-11-29

Base: `88b971a07efcb492d725faff6d3423bc7bb3d1db`, the native Wi-Fi candidate.
User report: Sileo can retrieve software; Safari shows white; wake is faster;
display frame rate still needs work; Weather cannot obtain location.

## Patch 0298

The vsync callback previously rearmed a relative timer after all its work. A
4 ms callback therefore made a nominal 16.667 ms interval approximately
20.667 ms, before scheduling delays. The new helper arms an absolute deadline
relative to callback entry. When work exceeds the deadline it skips elapsed
periods. Existing optional phase-alignment delays are preserved. This removes
one source of pacing drift; it does not establish stable 60 FPS on hardware.

After direct scanout, the CPU fallback selected the original framebuffer only
when a scaled overlay was alpha blended. A successful single-layer copy, raw
copy or first empty clear could leave the previous IOSurface selected. Switch
back after those writes too. A rejected pipe transition retains the old front
state. This fixes a reproducible control-flow defect; Safari's white page has
not been attributed to it.

Validation:

```sh
python3 tools/raphael/check-patch-series.py
python3 tools/raphael/test-fb-deadlines.py
python3 tools/raphael/test-fb-deadlines.py --through 297
```

The first command applies the complete selected-file patch chains. The second
compiles the replayed timer helper and `present()` method with host stubs and
tests deadlines, overrun, phase alignment, repeated pacing, CPU fallbacks and
empty-swap retention. The final command intentionally fails on the original
single-layer fallback. These checks do not replace an XNU build or device test.

## Safari and location

Sileo succeeding is evidence for an application network path. Safari still
needs process/crash, WebKit, TLS/time and rendering evidence from the same boot.
The source already includes FJCVTZS emulation; its presence alone does not prove
WebKit runs successfully.

The `gps/gps_service` string in `hakios.wifi.c` is a firmware service-directory
entry. No QMI LOC session or position-event integration with iOS locationd was
found in this source tree. A Wi-Fi connection and a running locationd do not
establish GNSS support. Network location is a separate path and remains untested.
No fake coordinates or forced authorization changes are made.

Use the bounded collector after reproducing each application problem:

```sh
python3 tools/raphael/collect-app-display.py \
  --known-hosts /mnt/e/Codex/2026-11-15/new-chat-2/outputs/raphael-expand40-20261128/ssh-known-hosts \
  --out /mnt/e/Codex/2026-11-29/sileo-safari-app-gps/work/device-diagnostics
```

Run under the WSL account that owns the existing SSH key. The collector reads
state and logs; it does not reboot, flash, restart services or edit preferences.
The cloud build of d7bcdb6 (run 46272562944) has now temporarily booted by
fastboot. SSH confirms kernel UUID a44edfff-4d4c-3b96-9efa-76f370c511b6.
Dynamic scrolling frame rate remains unverified.

A Settings watchdog stackshot shows its main thread waiting on
com.apple.locationd.synchronous. The locationd queues in turn wait on
com.apple.fairplayd.versioned, throttled by launchd. fairplayd.H2 repeatedly exits
with status 0. Unloading that job for this boot releases the wait: both main
threads return to their event loops. This is a reversible workaround for an
unresponsive dependency, not a GNSS implementation or a persistent service fix.

Safari's fresh SIGABRT occurs during application initialization. Offline
disassembly maps the throw to NSURL fileURLWithPath:isDirectory: called with the
icon cache directory derived from the Safari container. Both its app data and
shared group containers exist; runtime lookup still needs investigation.

## Network Follow-up (2026-11-30, Asia/Shanghai)

The user confirmed that Location Services now opens, while Weather still does
not locate. They then reported the Wi-Fi no-internet indication. Once en0 had
obtained a DHCP lease, the primary IPv4 route and DNS still belonged to USB
Ethernet (ue0), which preceded Wi-Fi in the network service order. Three
bounded HTTP/HTTPS requests timed out with NSURLErrorDomain -1001.

After backing up preferences, a bounded on-device helper used SCPreferences
and SCNetworkSetSetServiceOrder to move the existing en0 service to the front.
All other services were preserved. The committed settings selected the Wi-Fi
gateway and DNS, USB SSH remained available, and two subsequent probe rounds
returned HTTP 200 for all three URLs. The Weather domain root redirected to a
WeatherKit documentation page; this proves reachability, not a successful
weather-data or location request. No kernel rebuild was needed for this fix.
Reboot persistence and disappearance of the Wi-Fi UI warning remain untested.

CoreLocation reports that Location Services is enabled, consistent with both
mobile-user preference files. Cross-bundle authorization queries return zero,
but the matching cache disassembly shows that internal query failures also
return zero; this does not establish Weather's effective authorization.
No permission or coordinates were changed. Weather was suspended in the last
sample. Remote foreground testing was blocked by automatic approval even
after the user consented; that command did not execute. A fresh foreground
Weather test remains necessary before claiming working positioning.

## Cloud network result and GNSS follow-up

Network run 46286979164 completed successfully at f13b0b4e7e4b774b81eb1fb8779b304b6c05cb6d.
The downloaded arm64 tool passed archive checksums, Mach-O architecture checks
and cloud codesign verification. Its default read-only mode was also run on
the handset: en0 was already first, with ue0 retained for USB diagnostics.
The artifact is a network routing repair, not a GPS repair.

The internal CoreLocation query returned success=0 with output status=-1;
this confirms that its zero public result must not be read as Weather denial.
The GPS daemon had never been demanded in the observed boot, and Weather was
suspended in the latest stackshot. Neither observation establishes a crash.

The UniXNU wiki's `porting/baseband` guide points to UniXNU/QcomBaseband.
The reference was inspected at dd0199cf3300764ed52b23f4a47761f91fab21a2.
Its SC7180 / iOS 17 example provides ABM/CommCenter QMUX-to-QRTR integration.
However, `baseband/coachz_bb_channels.h` explicitly lists `gnss` among the
channels with no backend: they open and count writes but have no read data.
This reference is useful for bridge integration; it is not evidence of a
working GNSS implementation on SM8150 or iOS 18. A LOC-over-QMUX provider path
must be verified against the matching iOS ABI before changing system services.
SC7180 IPA register tables and fixed DMA addresses do not apply to Raphael.

The new `kern.sweet_qrtr_services` read-only sysctl reports the existing live
QRTR server table, including node zero and catalog overflow. It does not open
QMI clients, send protocol messages, start GNSS or contain coordinates. It is
diagnostic infrastructure, not the missing GPS bridge. It requires a kernel
containing this change; an unknown oid on the previous kernel is expected.

```sh
python3 tools/raphael/test-gps-status.py
python3 tools/raphael/gps-status.py \
  --known-hosts /path/to/known-hosts --out gps-status.json
```

## Follow-up (2026-11-30)

The 2026-11-30 Safari report still shows the same Foundation abort in
`fileURLWithPath:isDirectory:` after the existing 6-second
`containermanagerd` startup delay. The next kernel candidate raises that
one-time delay to 15 seconds so the `usermanagerd` readiness race can be
retested; this is not considered a fix until Safari survives a real device
launch. No Safari container data is deleted or rewritten by this change.

Weather still has no verified position. The modem's LOC announcement is not a
position stream, and this kernel change does not add a QMI LOC client or an
iOS `locationd` provider. A successful kernel build therefore cannot be
reported as a GPS or Weather fix.

The collector now captures gpsd launch state, possible transport nodes and the
QRTR catalog. `loc_service_announced` only records a modem service announcement;
it never sets `gnss_fix_verified` true. An overflow without LOC produces an
unknown result rather than claiming the modem lacks LOC. No Apple binaries,
handset diagnostic logs, coordinates, modem calibration or authentication
credentials are included in source commits.
