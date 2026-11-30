#!/usr/bin/env python3
"""Collect bounded, read-only Safari, location and display diagnostics over SSH."""
import argparse
from datetime import datetime, timezone
import json
from pathlib import Path
import subprocess
import time


SCRIPT = r'''
export PATH=/usr/bin:/bin:/usr/sbin:/sbin:/var/jb/usr/bin:/var/jb/usr/sbin:/usr/local/bin
printf '\n=== device_time_and_kernel ===\n'
date -u '+%Y-%m-%dT%H:%M:%SZ'
sysctl kern.uuid kern.bootargs kern.osrelease
printf '\n=== application_processes ===\n'
ps -A -o pid,ppid,stat,%cpu,comm | grep -E 'PID|Safari|WebKit|WebContent|Weather|locationd|Preferences|fairplay|backboardd|SpringBoard|configd'
printf '\n=== location_service ===\n'
launchctl print system/com.apple.locationd 2>&1 | head -c 12000
printf '\n=== gps_service ===\n'
launchctl print user/501/com.apple.gpsd 2>&1 | head -c 8000
printf '\n=== gnss_transport ===\n'
sysctl kern.sweet_qrtr_services 2>&1
printf '\n=== gnss_device_nodes ===\n'
for p in /dev/*; do
    case "$p" in *gps*|*gnss*|*qmi*|*qrtr*|*baseband*) printf '%s\n' "$p" ;; esac
done
printf '\n=== location_dependency ===\n'
launchctl print user/501/com.apple.fairplayd.H2 2>&1 | head -c 12000
printf '\n=== location_preferences ===\n'
if command -v defaults >/dev/null 2>&1; then
    defaults read /var/root/Library/Preferences/com.apple.locationd LocationServicesEnabled 2>&1
else
    echo 'defaults tool unavailable; permission state not inferred'
fi
printf '\n=== graphics_markers ===\n'
for p in /private/var/tmp/bgmtl.arm /private/var/tmp/bgmtl.off /private/var/tmp/bgmtl.sync /private/var/tmp/bgmtl-bb.off /private/var/tmp/bgmtl.defer; do
    if [ -e "$p" ]; then printf 'present %s\n' "$p"; else printf 'absent %s\n' "$p"; fi
done
printf '\n=== graphics_health_state ===\n'
for p in /private/var/tmp/bgmtl-bb.state /private/var/tmp/bgmtl-bb.off; do
    if [ -f "$p" ]; then
        printf '%s: ' "$p"
        head -c 512 "$p" 2>&1
        printf '\n'
    fi
done
printf '\n=== graphics_launches ===\n'
tail -n 15 /private/var/tmp/bgmtl-env.log 2>&1
printf '\n=== framebuffer_samples ===\n'
i=0
while [ "$i" -lt @SAMPLES@ ]; do
    printf 'SAMPLE %s ' "$i"
    date -u '+%Y-%m-%dT%H:%M:%SZ'
    sysctl kern.sweet_fb kern.sweet_gpu kern.sweet_wifi_step
    i=$((i + 1))
    [ "$i" -ge @SAMPLES@ ] || sleep 1
done
printf '\n=== recent_app_crash_names ===\n'
for d in /private/var/mobile/Library/Logs/CrashReporter /private/var/root/Library/Logs/CrashReporter; do
    [ ! -d "$d" ] || find "$d" -type f -mtime -3 \( -iname '*Safari*' -o -iname '*WebKit*' -o -iname '*WebContent*' -o -iname '*locationd*' -o -iname '*Weather*' -o -iname '*Preferences*' -o -iname '*fairplay*' \) -print
done
printf '\n=== recent_app_logs ===\n'
if command -v log >/dev/null 2>&1; then
    log show --last 3m --style compact --predicate 'process == "MobileSafari" OR process == "com.apple.WebKit.WebContent" OR process == "com.apple.WebKit.Networking" OR process == "com.apple.WebKit.GPU" OR process == "locationd" OR process == "Weather"' 2>&1 | head -c 1048576
else
    echo 'unified log tool unavailable'
fi
printf '\n=== collection_finished ===\n'
'''


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--host", default="root@192.168.7.2")
    ap.add_argument("--key", type=Path, default=Path.home() / ".ssh/raphael_ios_ed25519")
    ap.add_argument("--known-hosts", type=Path, required=True)
    ap.add_argument("--out", type=Path, required=True)
    ap.add_argument("--samples", type=int, default=15, choices=range(2, 61), metavar="2..60")
    args = ap.parse_args()
    args.out.mkdir(parents=True, exist_ok=True)
    stamp = datetime.now(timezone.utc).strftime("%Y%m%dT%H%M%SZ")
    log = args.out / f"app-display-{stamp}.log"
    metadata = log.with_suffix(".json")
    command = ["ssh", "-T", "-o", "BatchMode=yes", "-o", "IdentitiesOnly=yes",
               "-o", "StrictHostKeyChecking=yes", "-o", f"UserKnownHostsFile={args.known_hosts}",
               "-o", "ConnectTimeout=5", "-o", "ServerAliveInterval=4", "-o", "ServerAliveCountMax=2",
               "-i", str(args.key), args.host]
    began = time.monotonic()
    started = datetime.now(timezone.utc).isoformat()
    timed_out = False
    with log.open("xb") as stream:
        proc = subprocess.Popen(command, stdin=subprocess.PIPE, stdout=stream, stderr=subprocess.STDOUT)
        try:
            proc.communicate(SCRIPT.replace("@SAMPLES@", str(args.samples)).encode(),
                             timeout=args.samples + 60)
        except subprocess.TimeoutExpired:
            timed_out = True
            proc.kill()
            proc.communicate()
    metadata.write_text(json.dumps({
        "started_utc": started, "elapsed_seconds": round(time.monotonic() - began, 3),
        "ssh_exit": proc.returncode, "timed_out": timed_out,
        "requested_samples": args.samples, "log": log.name,
        "complete": proc.returncode == 0 and b"=== collection_finished ===" in log.read_bytes(),
        "interpretation": "Static UI is not an FPS benchmark. Latch observations are not unique panel refreshes. "
                          "A running locationd or an announced LOC service is not evidence of a GPS fix. "
                          "Missing commands or unknown sysctls mean unknown state."
    }, indent=2) + "\n")
    print(log)
    print(metadata)
    return 1 if timed_out or proc.returncode else 0


if __name__ == "__main__":
    raise SystemExit(main())
