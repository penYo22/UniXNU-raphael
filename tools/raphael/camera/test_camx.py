import struct
import unittest

import camx


def words(*items):
    return struct.pack(f'<{len(items)}Q', *items)


def fixture():
    """Synthetic V1.3.1 module; intentionally no vendor data in the fixture."""
    entries = [('cameraModuleData', b''), ('sensorDriverData', b'')]

    def add(name, raw):
        entries.append((name, raw))
        return len(entries)

    def settings(*pairs):
        rows = b''.join(words(0, add('slaveAddr', b''), reg, 1, add('registerData', words(val)),
                              2, 1, 0, 1, add('delayUs', words(0))) for reg, val in pairs)
        return len(pairs), add('regSetting', rows)

    cfg = [0] * 40
    cfg[1:5] = 1, add('moduleName', words(5, add('[0]', b'test\0\0\0\0'))), 15, add('sensorName', b'imx586_raphael\0\0')
    cfg[22:24] = 1, add('laneAssign', words(0x3210))
    entries[0] = 'cameraModuleData', words(1, 0, 0, 1, add('moduleConfiguration', words(*cfg)))
    driver = [0] * 101
    driver[:12] = 1, 0, 0, 15, cfg[4], 0x34, 2, 2, 0x16, 0x586, 0xffffffff, 1
    driver[12:16] = (7, add('powerSetting', words(7,1,5, 1,1,0, 6,1,0, 2,1,0, 3,1,0, 0,19200000,10, 8,1,2)),
                     7, add('powerSetting', words(8,0,2, 0,0,0, 3,0,0, 2,0,0, 6,0,0, 1,0,20, 7,0,0)))
    row = [0] * 34
    row[:5] = 3, 1, add('streamConfiguration', words(0, 43, 0, 0, 640, 480, 10, 1)), 800, 500
    row[10:12] = 30.0, 4
    row[18:20] = settings((0x112, 10), (0x113, 10), (0x114, 3), (0x34c, 2), (0x34d, 128),
                          (0x34e, 1), (0x34f, 224), (0x342, 3), (0x343, 32), (0x340, 1),
                          (0x341, 244), (0x678, 11), (0x678, 22))
    modes = add('resolutionData', struct.pack('<10Qd23Q', *row))
    driver[40:42] = 1, add('resolutionInfo', words(0, 0, 1, modes))
    driver[55:63] = (*settings((0x100, 1)), *settings((0x100, 0)), *settings((0x104, 1)), *settings((0x104, 0)))
    driver[67:69] = 1, add('initSettings', words(0, *settings((0x123, 4))))
    entries[1] = 'sensorDriverData', words(*driver)
    settings((0x321, 1))  # unrelated peripheral data
    directory, pool, at = bytearray(), bytearray(), {}
    for ident, (name, value) in enumerate(entries, 1):
        directory.extend(camx.SYMBOL.pack(ident, name.encode(), int(ident <= 2), 0, len(pool), len(value)))
        at.setdefault(name, len(pool))
        pool.extend(value)
    start = 0xe8 + len(directory)
    header = bytearray(0xe8)
    struct.pack_into('<28sI8x112sII', header, 0, b'QTI Chromatix Header', start+len(pool)+24, camx.VERSION, 160, 3)
    struct.pack_into('<9Q', header, 160, 0, 0xe8, len(directory), 1, start, len(pool), 2, start+len(pool), 24)
    return header + directory + pool + bytes(24), {key: start+offset for key, offset in at.items()}


class ModuleTests(unittest.TestCase):
    def test_all_links_and_order(self):
        data, _ = fixture()
        result = camx.Module(data).decode()
        self.assertEqual(result['supplier'], 'test')
        self.assertEqual(result['address_7bit'], 0x1a)
        self.assertEqual(result['modes'][0]['width'], 640)
        self.assertEqual(result['tables']['init'], [(0x123, 4, 1, 0)])
        self.assertEqual(result['tables']['mode0'][-2:], [(0x678, 11, 1, 0), (0x678, 22, 1, 0)])

    def test_bad_directory_and_truncation(self):
        data, _ = fixture()
        for length in [0, 159, 232, len(data)-1]:
            with self.assertRaises(ValueError):
                camx.Module(data[:length])
        for offset in (40, 152, 168, 176, 192, 200, 0xe8, 0xe8+56, 0xe8+64):
            broken = data.copy()
            broken[offset] ^= 1
            with self.subTest(offset=offset), self.assertRaises(ValueError):
                camx.Module(broken).decode()

    def test_wrong_references_counts_and_unsafe_settings(self):
        data, positions = fixture()
        for name, index, value in [('sensorDriverData', 4, 2), ('sensorDriverData', 5, 0x35),
                                   ('sensorDriverData', 9, 0x363), ('sensorDriverData', 12, 4),
                                   ('powerSetting', 0, 6), ('powerSetting', 16, 24000000),
                                   ('resolutionInfo', 2, 0xffffffffffffffff), ('resolutionData', 1, 2),
                                   ('resolutionData', 10, 0x7ff8000000000000), ('resolutionData', 11, 2),
                                   ('resolutionData', 19, 100000), ('streamConfiguration', 4, 800),
                                   ('regSetting', 0, 1), ('regSetting', 3, 3), ('regSetting', 7, 3),
                                   ('registerData', 0, 256), ('delayUs', 0, 2000000)]:
            broken = data.copy()
            struct.pack_into('<Q', broken, positions[name] + 8*index, value)
            with self.subTest(name=name, index=index), self.assertRaises(ValueError):
                camx.Module(broken).decode()


if __name__ == '__main__':
    unittest.main()
