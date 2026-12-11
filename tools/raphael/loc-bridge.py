#!/usr/bin/env python3
"""Local LOC session control and offline SLOC snapshot replay.

Default operation is offline replay or a read-only local status. An explicit
--start requests one real modem session on Darwin as root. This is not an iOS
locationd provider and does not change application location permissions.
Coordinates stay in private raw artifacts; console output contains status only.
"""
import argparse
import ctypes
from contextlib import contextmanager
import errno
import json
import os
from pathlib import Path
import struct
import sys
import time

from qmi_loc_report import decode_position

HEADER = struct.Struct('<6I')
RECORD = struct.Struct('<6IQ')
QMI = struct.Struct('<BHHH')
MAGIC = 0x434F4C53
MAX_PACKET = 4096
MAX_RECORDS = 8
MAX_SNAPSHOT = HEADER.size + MAX_RECORDS * (RECORD.size + MAX_PACKET)
STATE_DONE, STATE_FAILED = 9, 10
OUTCOME_GNSS = 1
STATUS_FIELDS = set(('format configured ready pending state outcome generation session '
                     'endpoint_known node port start_accepted gnss_fix stop_acked session_status '
                     'send_error qmi_error stop_error malformed ignored records dropped '
                     'engine_indications engine_state sv_indications sv_total sv_search sv_track intermediate_indications '
                     'reject_source reject_deadline reject_malformed reject_other reject_last_reason '
                     'reject_last_flag reject_last_transaction reject_last_message reject_last_length '
                     'reject_last_node reject_last_port').split())


def parse_status(data):
    if isinstance(data, bytes):
        data = data.rstrip(b'\0').decode('ascii')
    fields = {}
    for item in data.split():
        key, sep, value = item.partition('=')
        if not sep or key in fields or key not in STATUS_FIELDS or not value.isascii() or not value.isdecimal():
            raise ValueError('malformed LOC status')
        number = int(value)
        if number > 0xFFFFFFFF:
            raise ValueError('LOC status value overflow')
        fields[key] = number
    if set(fields) != STATUS_FIELDS or fields['format'] != 2:
        raise ValueError('unsupported or incomplete LOC status')
    if (fields['state'] > STATE_FAILED or fields['outcome'] > 9 or fields['session'] > 255 or
            fields['pending'] > 2 or fields['records'] > MAX_RECORDS or fields['engine_state'] > 2 or
            fields['reject_last_reason'] > 4 or fields['reject_last_flag'] > 255 or
            fields['reject_last_transaction'] > 65535 or fields['reject_last_message'] > 65535 or
            fields['sv_total'] > 255 or fields['sv_search'] + fields['sv_track'] > fields['sv_total'] or
            any(fields[k] > 1 for k in ('configured', 'ready', 'endpoint_known', 'start_accepted', 'gnss_fix', 'stop_acked'))):
        raise ValueError('invalid LOC status range')
    return fields


def packet_fields(packet):
    fields = {}
    offset = QMI.size
    while offset < len(packet):
        if len(packet) - offset < 3:
            raise ValueError('truncated LOC TLV')
        tag, size = struct.unpack_from('<BH', packet, offset)
        offset += 3
        if tag in fields or size > len(packet) - offset:
            raise ValueError('duplicate or truncated LOC TLV')
        fields[tag] = packet[offset:offset + size]
        offset += size
    return fields


def parse_snapshot(data):
    if len(data) < HEADER.size or len(data) > MAX_SNAPSHOT:
        raise ValueError('invalid SLOC snapshot length')
    magic, version, generation, count, dropped, total = HEADER.unpack_from(data)
    if magic != MAGIC or version != 1 or count > MAX_RECORDS or total != len(data):
        raise ValueError('invalid SLOC snapshot header')
    records, seen = [], set()
    offset = HEADER.size
    for _ in range(count):
        if len(data) - offset < RECORD.size:
            raise ValueError('truncated SLOC record')
        sequence, record_generation, node, port, session, size, received = RECORD.unpack_from(data, offset)
        offset += RECORD.size
        if (not sequence or not generation or record_generation != generation or not port or session > 255 or
                size < QMI.size or size > MAX_PACKET or size > len(data) - offset or sequence in seen):
            raise ValueError('invalid SLOC record fields')
        seen.add(sequence)
        packet = data[offset:offset + size]
        flag, transaction, message, payload_length = QMI.unpack_from(packet)
        if flag not in (2, 4) or payload_length != size - QMI.size:
            raise ValueError('invalid QMI packet in SLOC snapshot')
        if ((flag == 2 and message not in (0x21, 0x22, 0x23)) or (flag == 4 and message != 0x24)):
            raise ValueError('unexpected LOC packet type')
        if records and (node, port, session) != (records[0]['node'], records[0]['port'], records[0]['session']):
            raise ValueError('mixed LOC endpoint or session in snapshot')
        fields = packet_fields(packet)
        result = error = None
        if flag == 2:
            if not transaction or len(fields.get(2, b'')) != 4:
                raise ValueError('missing LOC command result')
            result, error = struct.unpack('<HH', fields[2])
            if result > 1 or result == 0 and error != 0:
                raise ValueError('invalid LOC command result')
        else:
            decode_position(packet, session)
        records.append(dict(sequence=sequence, generation=record_generation, node=node, port=port,
                            session=session, received_ms=received, flag=flag, transaction=transaction,
                            message=message, packet=packet, result=result, error=error))
        offset += size
    if offset != len(data):
        raise ValueError('trailing SLOC snapshot bytes')
    return dict(generation=generation, dropped=dropped, records=records)


def report_summary(snapshot, status=None, live=False):
    usable = satellite = False
    reports = 0
    session_status = None
    for record in snapshot['records']:
        if record['flag'] != 4:
            continue
        value, position = decode_position(record['packet'], record['session'])
        reports += 1
        session_status = value
        usable |= position is not None
        satellite |= position is not None and position['satellite_used'] is True
    acknowledgements = {r['message'] for r in snapshot['records']
                        if r['flag'] == 2 and r['result'] == 0 and r['error'] == 0}
    source_matches = bool(status and all((r['node'], r['port'], r['session']) ==
                          (status['node'], status['port'], status['session']) for r in snapshot['records']))
    confirmed = bool(live and status and status['generation'] == snapshot['generation'] and
                     status['pending'] == 0 and status['state'] == STATE_DONE and
                     status['outcome'] == OUTCOME_GNSS and status['start_accepted'] == 1 and
                     status['stop_acked'] == 1 and status['gnss_fix'] == 1 and satellite and
                     source_matches and {0x22, 0x23} <= acknowledgements)
    return dict(mode='live' if live else 'offline_replay', generation=snapshot['generation'],
                records=len(snapshot['records']), dropped=snapshot['dropped'], position_reports=reports,
                session_status=session_status, usable_position_in_packets=usable,
                satellite_used_in_packets=satellite, gnss_fix_verified=confirmed,
                ios_provider_installed=False)


class LocalSysctl:
    def __init__(self):
        if sys.platform != 'darwin':
            raise OSError('local LOC sysctls require Darwin; use --replay for offline validation')
        self.lib = ctypes.CDLL(None, use_errno=True)
        self.call = self.lib.sysctlbyname
        self.call.argtypes = (ctypes.c_char_p, ctypes.c_void_p, ctypes.POINTER(ctypes.c_size_t),
                              ctypes.c_void_p, ctypes.c_size_t)
        self.call.restype = ctypes.c_int

    def read(self, name, maximum=MAX_SNAPSHOT):
        capacity = ctypes.c_size_t(maximum)
        buffer = ctypes.create_string_buffer(maximum)
        if self.call(name.encode('ascii'), buffer, ctypes.byref(capacity), None, 0):
            code = ctypes.get_errno()
            raise OSError(code, os.strerror(code))
        if capacity.value > maximum:
            raise ValueError('oversized LOC sysctl response')
        return buffer.raw[:capacity.value]

    def status(self):
        return parse_status(self.read('kern.sweet_loc_status', 2048))

    def control(self, seconds):
        value = ctypes.c_int(seconds)
        if self.call(b'kern.sweet_loc_control', None, None, ctypes.byref(value), ctypes.sizeof(value)):
            code = ctypes.get_errno()
            raise OSError(code, os.strerror(code))


def private_directory(path):
    path = Path(path)
    path.mkdir(mode=0o700, parents=True, exist_ok=False)
    os.chmod(path, 0o700)
    return path


def private_write(path, data):
    flags = os.O_WRONLY | os.O_CREAT | os.O_EXCL | getattr(os, 'O_NOFOLLOW', 0)
    descriptor = os.open(path, flags, 0o600)
    try:
        os.fchmod(descriptor, 0o600)
        with os.fdopen(descriptor, 'wb') as stream:
            descriptor = None
            stream.write(data)
    finally:
        if descriptor is not None:
            os.close(descriptor)


@contextmanager
def exclusive_session(path=Path('/var/run/sweet-loc.lock')):
    import fcntl
    import stat
    descriptor = os.open(path, os.O_WRONLY | os.O_CREAT | getattr(os, 'O_NOFOLLOW', 0), 0o600)
    try:
        info = os.fstat(descriptor)
        if not stat.S_ISREG(info.st_mode) or info.st_uid != os.geteuid():
            raise PermissionError('LOC control lock must be a regular file owned by this user')
        os.fchmod(descriptor, 0o600)
        fcntl.flock(descriptor, fcntl.LOCK_EX | fcntl.LOCK_NB)
        yield
    finally:
        os.close(descriptor)


def run_session(api, seconds, output, *, clock=time.monotonic, pause=time.sleep):
    """Start only from an idle generation; always stop and confirm owner cleanup."""
    initial = api.status()
    if initial['pending'] or initial['state'] in range(1, 9):
        raise OSError(errno.EBUSY, 'a LOC session is already active')
    started = False
    generation = None
    expected_generation = (initial['generation'] + 1) & 0xFFFFFFFF or 1
    latest = initial
    seen = set()
    snapshots = []
    stop_confirmed = False
    try:
        api.control(seconds)
        started = True
        deadline = clock() + seconds + 4.0
        acknowledgement_deadline = clock() + 3.0
        while clock() < deadline:
            latest = api.status()
            if generation is None:
                if latest['generation'] == expected_generation and latest['pending'] == 0:
                    generation = latest['generation']
                elif latest['generation'] not in (initial['generation'], expected_generation):
                    raise RuntimeError('another LOC generation replaced this request')
                elif clock() >= acknowledgement_deadline:
                    raise TimeoutError('LOC owner did not acknowledge a new generation')
                else:
                    pause(0.05)
                    continue
            if latest['generation'] != generation:
                raise RuntimeError('LOC generation changed during this session')
            raw = api.read('kern.sweet_loc_packets')
            snapshot = parse_snapshot(raw)
            if snapshot['generation'] != generation:
                raise RuntimeError('LOC status and snapshot generation disagree')
            changed = False
            for record in snapshot['records']:
                identity = (generation, record['sequence'])
                if identity not in seen:
                    seen.add(identity)
                    changed = True
                    private_write(output / f"g{generation}-r{record['sequence']}.qmi", record['packet'])
            if changed or not snapshots:
                private_write(output / f'snapshot-{len(snapshots):04d}.sloc', raw)
                snapshots.append(snapshot)
            if latest['pending'] == 0 and latest['state'] in (STATE_DONE, STATE_FAILED):
                break
            pause(0.1)
        else:
            raise TimeoutError('LOC session exceeded its deadline')
    finally:
        if started:
            # The integer control ABI has no compare-and-stop operation. Check
            # ownership before STOP; cooperating callers must use this tool exclusively.
            current = api.status()
            owns_generation = current['generation'] == expected_generation
            owns_pending = current['generation'] == initial['generation'] and current['pending'] == 1
            already_cancelled = (generation is None and current['generation'] == initial['generation'] and
                                 current['pending'] == 0 and current['state'] not in range(1, 9))
            if not (owns_generation or owns_pending or already_cancelled):
                raise RuntimeError('LOC ownership changed; refusing to stop another generation')
            if not already_cancelled:
                api.control(0)
            cleanup_deadline = clock() + 3.5
            while clock() < cleanup_deadline:
                latest = api.status()
                if generation is not None and latest['generation'] != generation:
                    raise RuntimeError('LOC generation changed before stop confirmation')
                if latest['pending'] == 0 and latest['state'] not in range(1, 9):
                    stop_confirmed = True
                    break
                pause(0.05)
            if not stop_confirmed:
                raise TimeoutError('LOC owner did not confirm bounded Stop cleanup')
    # Retain every observed report, even if intermediate packets later wrap the ring.
    all_records = { (r['generation'], r['sequence']): r for s in snapshots for r in s['records'] }
    combined = dict(generation=generation, dropped=max((s['dropped'] for s in snapshots), default=0),
                    records=list(all_records.values()))
    result = report_summary(combined, latest, live=True)
    result['stop_cleanup_confirmed'] = stop_confirmed
    result['status'] = latest
    private_write(output / 'result.json', (json.dumps(result, indent=2) + '\n').encode())
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--replay', type=Path, help='decode a local SLOC snapshot without requesting a position')
    parser.add_argument('--start', type=int, metavar='SECONDS', help='explicitly request one local LOC session (1..300)')
    parser.add_argument('--out', type=Path, help='new private output directory, required for --start')
    args = parser.parse_args()
    if args.replay and args.start is not None:
        parser.error('--replay and --start are mutually exclusive')
    if args.start is not None and (not 1 <= args.start <= 300 or args.out is None):
        parser.error('--start requires 1..300 seconds and a new --out directory')
    try:
        if args.replay:
            with args.replay.open('rb') as stream:
                raw = stream.read(MAX_SNAPSHOT + 1)
            result = report_summary(parse_snapshot(raw))
        else:
            if os.geteuid() != 0:
                raise PermissionError('root is required to read or control LOC sysctls')
            api = LocalSysctl()
            if args.start is None:
                result = dict(mode='read_only', status=api.status(), ios_provider_installed=False)
            else:
                with exclusive_session():
                    result = run_session(api, args.start, private_directory(args.out))
        print(json.dumps(result, indent=2))
        return 0 if args.start is None or result['gnss_fix_verified'] else 1
    except (OSError, ValueError, RuntimeError, TimeoutError) as error:
        parser.exit(2, f'{error}\n')


if __name__ == '__main__':
    raise SystemExit(main())
