"""Decode one LOC v2 Position Report from a QRTR service payload (no QMUX prefix).

The caller must associate the datagram with the LOC service endpoint and its
active session. The command-line replay prints status, never coordinates.
"""
import argparse
import json
import math
import struct
from pathlib import Path


HEADER = struct.Struct("<BHHH")
TLV = struct.Struct("<BH")
# libqmi data/qmi-service-loc.json: LOC Position Report indication 0x0024
FIELDS = {1: "<I", 2: "<B", 0x10: "<d", 0x11: "<d", 0x12: "<f", 0x23: "<I", 0x25: "<Q"}


def decode_position(packet, expected_session):
    if not 0 <= expected_session <= 255 or len(packet) < HEADER.size:
        raise ValueError("invalid session or short QMI header")
    flag, _, msg, length = HEADER.unpack_from(packet)
    if (flag, msg, length) != (4, 0x24, len(packet) - HEADER.size):
        raise ValueError("expected exactly one LOC v2 Position Report")
    fields = {}
    offset = HEADER.size
    while offset < len(packet):
        if len(packet) - offset < TLV.size:
            raise ValueError("truncated LOC TLV")
        tag, size = TLV.unpack_from(packet, offset)
        offset += TLV.size
        if size > len(packet) - offset:
            raise ValueError("truncated LOC field")
        if tag in FIELDS:
            fmt = FIELDS[tag]
            if tag in fields or size != struct.calcsize(fmt):
                raise ValueError("duplicate field or wrong LOC field width")
            fields[tag], = struct.unpack_from(fmt, packet, offset)
        offset += size
    if 1 not in fields or fields.get(2) != expected_session:
        raise ValueError("missing status or wrong LOC session")
    status = fields[1]
    if status != 0:
        return status, None
    lat, lon = fields.get(0x10), fields.get(0x11)
    if lat is None or lon is None or not (-90 <= lat <= 90 and -180 <= lon <= 180):
        raise ValueError("successful report without valid coordinates")
    accuracy = fields.get(0x12)
    if accuracy is not None and not (math.isfinite(accuracy) and accuracy >= 0):
        raise ValueError("invalid horizontal uncertainty")
    return status, {"latitude": lat, "longitude": lon, "horizontal_uncertainty_m": accuracy,
                    "satellite_used": bool(fields[0x23] & 1) if 0x23 in fields else None,
                    "utc_ms": fields.get(0x25)}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("packet", type=Path)
    parser.add_argument("--session", type=int, required=True)
    args = parser.parse_args()
    try:
        with args.packet.open("rb") as stream:
            packet = stream.read(HEADER.size + 0x10000)
        status, position = decode_position(packet, args.session)
    except (ValueError, OSError) as error:
        parser.exit(2, f"{error}\n")
    print(json.dumps({"session_status": status, "usable_position": position is not None,
                      "satellite_used": position["satellite_used"] if position else None}))


if __name__ == "__main__":
    main()
