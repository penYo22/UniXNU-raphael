#!/usr/bin/env python3
"""Read Raphael CamX sensor modules offline. No device access or power control."""
import argparse
import hashlib
import json
from pathlib import Path
import struct


VERSION = b'Parameter Parser V1.3.1 (1807311300)'
SYMBOL = struct.Struct('<Q32s4Q')
MAX_SIZE = 1024 * 1024
PORTS = ('imx586_raphael', 'ov8856_raphael', 's5k3t2_raphael', 's5k3l6_raphael')


def require(condition, message):
    if not condition:
        raise ValueError(message)


class Module:
    def __init__(self, data):
        require(0xe8 <= len(data) <= MAX_SIZE and data[:28].rstrip(b'\0') == b'QTI Chromatix Header'
                and struct.unpack_from('<I', data, 28)[0] == len(data), 'invalid module header or length')
        require(data[40:152].rstrip(b'\0') == VERSION, 'unsupported CamX parser version')
        require(struct.unpack_from('<II', data, 152) == (160, 3), 'invalid section directory')
        sections = []
        end = 0xe8
        for i, (kind, start, size) in enumerate(struct.iter_unpack('<3Q', data[160:0xe8])):
            require(kind == i and start == end and start + size <= len(data), 'invalid section range')
            end += size
            sections.append(data[start:end])
        symbols, pool, tail = sections
        require(end == len(data) and tail == bytes(24) and len(symbols) % SYMBOL.size == 0,
                'invalid symbol directory')
        self.entries = {}
        end = 0
        for ident, name, kind, _, offset, size in SYMBOL.iter_unpack(symbols):
            require(ident == len(self.entries) + 1 and offset == end and size % 8 == 0
                    and offset + size <= len(pool), 'invalid symbol range or number')
            end += size
            self.entries[ident] = (name.rstrip(b'\0').decode('ascii'), kind, pool[offset:end])
        require(end == len(pool), 'incomplete symbol pool')

    def get(self, ident, name, size, kind=0):
        label, tag, raw = self.entries.get(ident, (None, None, None))
        require((label, tag) == (name, kind) and len(raw) == size, f'invalid {name} reference {ident}')
        return raw

    def words(self, ident, name, count, kind=0):
        return struct.unpack(f'<{count}Q', self.get(ident, name, count * 8, kind))

    def text(self, count, ident, name):
        require(1 < count <= 64, 'invalid string length')
        raw = self.get(ident, name, (count + 7) // 8 * 8)
        require(not any(raw[count-1:]) and b'\0' not in raw[:count-1], 'invalid string terminator')
        return raw[:count-1].decode('ascii')

    def power(self, count, ident):
        require(1 <= count <= 16, 'invalid power count')
        steps = list(struct.iter_unpack('<3Q', self.get(ident, 'powerSetting', count * 24)))
        for kind, value, delay in steps:
            require(kind in (0, 1, 2, 3, 6, 7, 8) and delay <= 1000 and
                    value in ((0, 19200000) if kind == 0 else (0, 1)), 'unknown power step')
        return steps

    def table(self, count, ident):
        require(1 <= count <= 1024, 'invalid register count')
        raw = self.get(ident, 'regSetting', count * 80)
        result = []
        for override, slave, reg, n, value, ab, db, op, timed, delay in struct.iter_unpack('<10Q', raw):
            require((override, n, ab, op, timed) == (0, 1, 2, 0, 1) and db in (1, 2),
                    'unsupported register operation')
            self.get(slave, 'slaveAddr', 0)
            word, = self.words(value, 'registerData', 1)
            us, = self.words(delay, 'delayUs', 1)
            require(reg <= 0xffff and word < 1 << (8 * db) and us <= 1000000, 'register out of range')
            result.append((reg, word, db, us))
        return result

    def decode(self):
        module = self.words(1, 'cameraModuleData', 5, 1)
        driver = self.words(2, 'sensorDriverData', 101, 1)
        require(module[:4] == (1, 0, 0, 1) and driver[:3] == (1, 0, 0), 'unexpected driver layout')
        cfg = self.words(module[4], 'moduleConfiguration', 40)
        port = cfg[0]
        name = self.text(*driver[3:5], 'sensorName')
        require(port < len(PORTS) and name == PORTS[port] == self.text(*cfg[3:5], 'sensorName')
                and cfg[1] == cfg[22] == 1 and cfg[5] == cfg[7] == 0, 'unexpected sensor configuration')
        supplier = self.text(*self.words(cfg[2], 'moduleName', 2), '[0]')
        lanes, = self.words(cfg[23], 'laneAssign', 1)
        slave, ab, db, reg, chip, mask, freq = driver[5:12]
        require(0 < slave < 0x100 and not slave & 1 and ab == db == 2 and reg <= 0xffff
                and 0 < chip <= 0xffff and mask == 0xffffffff and lanes == 0x3210, 'invalid bus or ID')
        require(driver[40] == driver[67] == 1, 'expected one resolution group and one init group')
        _, _, count, ref = self.words(driver[41], 'resolutionInfo', 4)
        require(1 <= count <= 16, 'invalid resolution count')
        # V1.3.1 has 34 words per mode. Follow typed links, never the adjacency
        # of regSetting symbols: actuator, EEPROM and flash use that name too.
        raw = self.get(ref, 'resolutionData', count * 272)
        tables = {'init': self.table(*self.words(driver[68], 'initSettings', 3)[1:])}
        for index, key in enumerate(('on', 'off', 'hold_on', 'hold_off')):
            tables[key] = self.table(*driver[55+2*index:57+2*index])
        modes = []
        for index, row in enumerate(struct.iter_unpack('<10Qd23Q', raw)):
            require(1 <= row[1] <= 4 and 0 < row[10] <= 1000 and 1 <= row[11] <= 4
                    and row[15] in (0, 1), 'invalid mode')
            streams = list(struct.iter_unpack('<8Q', self.get(row[2], 'streamConfiguration', row[1] * 64)))
            _, dt, x, y, width, height, bits, kind = streams[0]
            require((dt, bits, kind) == (0x2b, 10, 1) and 0 < width <= 8192 and 0 < height <= 8192,
                    'invalid primary RAW10 stream')
            modes.append(dict(width=width, height=height, x=x, y=y, streams=streams, cfa=row[0],
                              line_length=row[3], frame_length=row[4], pixel_clock=row[7], fps=row[10],
                              lanes=row[11], settle=row[14], cphy=bool(row[15])))
            tables[f'mode{index}'] = self.table(*row[18:20])
        result = dict(sensor=name, supplier=supplier, port=port, address_7bit=slave >> 1,
                      id_reg=reg, chip_id=chip, id_mask=mask, frequency_mode=freq, lane_assign=lanes,
                      power_up=self.power(*driver[12:14]), power_down=self.power(*driver[14:16]),
                      modes=modes, tables=tables)
        if port == 0:
            check_main(result)
        return result


def check_main(profile):
    tables = profile['tables']
    require((profile['address_7bit'], profile['id_reg'], profile['chip_id']) == (0x1a, 0x16, 0x586),
            'unexpected IMX586 identity')
    # The two custom supplies are different rails on Raphael. Never infer
    # their order from another SM8150 board or reverse the up list for off.
    require(profile['power_up'] == [(7, 1, 5), (1, 1, 0), (6, 1, 0), (2, 1, 0), (3, 1, 0),
                                    (0, 19200000, 10), (8, 1, 2)] and
            profile['power_down'] == [(8, 0, 2), (0, 0, 0), (3, 0, 0), (2, 0, 0), (6, 0, 0),
                                      (1, 0, 20), (7, 0, 0)], 'unexpected IMX586 power sequence')
    require(tables['on'] == [(0x100, 1, 1, 0)] and tables['off'] == [(0x100, 0, 1, 0)],
            'unexpected IMX586 stream control')
    for i, mode in enumerate(profile['modes']):
        writes = tables[f'mode{i}']
        # Mode 3 reprograms four PDAF registers. Only the cross-check uses
        # final values; retaining all writes in order is essential for playback.
        values = {reg: value for reg, value, _, _ in writes}
        require(all(w[2] == 1 for w in writes) and 0x100 not in values and mode['lanes'] == 4
                and not mode['cphy'] and [values.get(r) for r in (0x112, 0x113, 0x114)] == [10, 10, 3],
                'invalid IMX586 four-lane RAW10 settings')
        for key, reg in (('width', 0x34c), ('height', 0x34e), ('line_length', 0x342), ('frame_length', 0x340)):
            require(reg in values and reg+1 in values and values[reg]*256 + values[reg+1] == mode[key],
                    f'IMX586 mode {i} {key} mismatch')


def report(path, include_tables=False):
    with path.open('rb') as source:
        data = source.read(MAX_SIZE + 1)
    profile = Module(data).decode()
    profile['source_sha256'] = hashlib.sha256(data).hexdigest()
    if not include_tables:
        profile['tables'] = {key: {'count': len(rows), 'sha256': hashlib.sha256(
            b''.join(struct.pack('<HHBI', *r) for r in rows)).hexdigest()}
            for key, rows in profile['tables'].items()}
    return profile


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('modules', nargs='+', type=Path)
    parser.add_argument('--tables', action='store_true', help='include private register data in local output')
    args = parser.parse_args()
    try:
        print(json.dumps([report(p, args.tables) for p in args.modules], indent=2))
    except (OSError, ValueError) as error:
        parser.error(str(error))
