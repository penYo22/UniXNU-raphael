#!/usr/bin/env python3
"""Read existing QRTR announcements over SSH. Never starts a positioning session."""
import argparse
from datetime import datetime, timezone
import json
from pathlib import Path
import re
import subprocess


SERVICE = re.compile(r"^service=(\d+) version=(\d+) instance=(\d+) node=(\d+) port=(\d+)$")
HEADER = re.compile(r"^format=1 peer_known=([01]) peer=(\d+) overflowed=([01])$")


def parse_snapshot(text):
    lines = text.rstrip("\0\r\n").splitlines()
    if not lines or not (header := HEADER.fullmatch(lines[0])):
        raise ValueError("missing or unsupported QRTR snapshot header")
    services = []
    for line in lines[1:]:
        if not (entry := SERVICE.fullmatch(line)):
            raise ValueError("invalid QRTR service entry")
        values = list(map(int, entry.groups()))
        if any(value > 0xffffffff for value in values) or values[1] > 255 or values[2] > 0xffffff:
            raise ValueError("QRTR service field out of range")
        services.append(dict(zip(("service", "version", "instance", "node", "port"), values)))
    peer = int(header[2])
    if peer > 0xffffffff or len(services) > 64:
        raise ValueError("QRTR snapshot exceeds format limits")
    loc_announced = any(item["service"] == 0x10 for item in services)
    overflowed = header[3] == "1"
    return {"peer_known": header[1] == "1", "peer": peer, "services": services,
            "catalog_overflowed": overflowed,
            "loc_service_announced": loc_announced if loc_announced or not overflowed else None,
            "gnss_fix_verified": False}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", default="root@192.168.7.2")
    parser.add_argument("--key", type=Path, default=Path.home() / ".ssh/raphael_ios_ed25519")
    parser.add_argument("--known-hosts", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    command = ["ssh", "-T", "-o", "BatchMode=yes", "-o", "IdentitiesOnly=yes",
               "-o", "StrictHostKeyChecking=yes", "-o", f"UserKnownHostsFile={args.known_hosts}",
               "-o", "ConnectTimeout=5", "-o", "ServerAliveInterval=4", "-o", "ServerAliveCountMax=2",
               "-i", str(args.key), args.host,
               "export PATH=/usr/bin:/bin:/usr/sbin:/sbin:/var/jb/usr/bin:/var/jb/usr/sbin; "
               "sysctl -n kern.sweet_qrtr_services"]
    report = {"captured_utc": datetime.now(timezone.utc).isoformat(), "read_only": True,
              "gnss_fix_verified": False}
    try:
        result = subprocess.run(command, stdin=subprocess.DEVNULL, capture_output=True, timeout=20)
        report["ssh_exit"] = result.returncode
        if result.returncode:
            report["status"] = "unavailable"
            report["error"] = result.stderr.decode(errors="replace")[:1000]
        else:
            report.update(parse_snapshot(result.stdout.decode().rstrip("\0")))
            report["status"] = "observed"
    except (subprocess.TimeoutExpired, OSError, UnicodeError, ValueError) as error:
        report["status"] = "unavailable"
        report["error"] = str(error)[:1000]
    args.out.parent.mkdir(parents=True, exist_ok=True)
    args.out.write_text(json.dumps(report, indent=2) + "\n")
    print(json.dumps(report, indent=2))
    return 0 if report["status"] == "observed" else 1


if __name__ == "__main__":
    raise SystemExit(main())
