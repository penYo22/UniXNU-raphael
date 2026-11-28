import struct
import unittest

from wcn3990_metadata import firmware_api5


class FirmwareApiTest(unittest.TestCase):
    def test_snoc_api(self):
        data = firmware_api5()
        self.assertEqual(data[:12], b'QCA-ATH10K\x00\x00')
        ies = {}
        pos = 12
        while pos < len(data):
            kind, length = struct.unpack_from('<II', data, pos)
            self.assertNotIn(kind, ies)
            end = pos + 8 + length
            ies[kind] = data[pos+8:end]
            pos = (end + 3) & ~3
            self.assertEqual(data[end:pos], bytes(pos-end))
        self.assertEqual(pos, len(data))
        self.assertEqual(set(ies), {1, 2, 5, 6})
        self.assertEqual(int.from_bytes(ies[2], 'little'), (1<<6) | (1<<18) | (1<<19))
        self.assertEqual(struct.unpack('<I', ies[5]), (4,))
        self.assertEqual(struct.unpack('<I', ies[6]), (3,))


if __name__ == '__main__':
    unittest.main()
