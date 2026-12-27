"""Full-sized synthetic buffers only. No capture devices or user images."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest


class Raw10(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        tmp = tempfile.TemporaryDirectory(prefix='raphael-raw10-')
        cls.addClassCleanup(tmp.cleanup)
        cls.root = Path(tmp.name)
        cls.tool = cls.root/'camera-raw10'
        subprocess.run([os.environ.get('CLANG', 'clang'), '-std=c11', '-D_POSIX_C_SOURCE=200809L',
                        '-D_DARWIN_C_SOURCE=1',  # Darwin hides O_NOFOLLOW in strict POSIX mode.
                        '-O2', '-Wall', '-Wextra', '-Werror', '-pedantic',
                        str(Path(__file__).with_name('raw10.c')), '-o', cls.tool], check=True)

    def buffer(self, name, group, padding=b''):
        path = self.root/name
        row = group * 1000 + padding
        with path.open('wb') as stream:
            for _ in range(3000):
                stream.write(row)
        return path

    def compare(self, a, b, expected, stride=5000, vc='0', dt='0x2b'):
        proc = subprocess.run([self.tool, vc, dt, str(stride), a, b], text=True, capture_output=True, timeout=10)
        self.assertEqual(proc.returncode, expected, proc.stdout + proc.stderr)
        return proc.stdout

    def test_low_bits_and_padding(self):
        a = self.buffer('a', bytes([0, 1, 128, 255, 0xe4]), bytes(56))
        b = self.buffer('b', bytes([0, 1, 128, 255, 0xe5]), bytes(56))
        output = self.compare(a, b, 0, 5056)
        self.assertIn('buffer=0 min=0 max=1023 mean=385.500', output)
        self.assertIn('buffer=1 min=1 max=1023 mean=385.750', output)
        self.assertIn('changed_pixels=3000000 changed_rows=3000', output)
        b = self.buffer('b', bytes([0, 1, 128, 255, 0xe4]), b'\xff' * 56)
        self.assertIn('changed_pixels=0 changed_rows=0', self.compare(a, b, 5, 5056))

    def test_flat_or_incomplete(self):
        a = self.buffer('a', bytes(5))
        b = self.buffer('b', b'\xff' * 5)
        self.assertIn('mean=1023.000', self.compare(a, b, 4))
        for delta in (-5000, -1, 1):
            os.truncate(b, 15000000 + delta)
            self.assertEqual(self.compare(a, b, 3), '')
        self.assertEqual(self.compare(a, self.root/'missing', 3), '')
        fifo = self.root/'pipe'
        os.mkfifo(fifo)
        self.assertEqual(self.compare(fifo, a, 3), '')

    def test_reject_symlink_to_complete_frame(self):
        frame = self.buffer('frame', bytes([0, 1, 128, 255, 0xe4]))
        link = self.root/'link'
        link.symlink_to(frame)
        self.assertEqual(self.compare(link, frame, 3), '')
        self.assertEqual(self.compare(frame, link, 3), '')

    def test_auxiliary_stream_or_invalid_stride(self):
        for args in [dict(dt='0x34'), dict(vc='1'), dict(stride=4999), dict(stride=8193),
                     dict(stride='5000x'), dict(stride='-100'), dict(stride=2**64+5000)]:
            with self.subTest(args=args):
                self.assertEqual(self.compare('none', 'none', 2, **args), '')


if __name__ == '__main__':
    unittest.main()
