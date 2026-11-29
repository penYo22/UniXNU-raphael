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
At preparation time the phone was absent from `usbipd list`, WSL had no
`cdc_ether` interface, and USB SSH timed out. Hardware validation remains pending.
