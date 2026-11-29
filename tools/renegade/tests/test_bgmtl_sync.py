import os
from pathlib import Path
import runpy
import tempfile
import unittest
from unittest.mock import patch


bgmtl_arm = runpy.run_path(str(Path(__file__).resolve().parents[1] / 'root_tweaks18.py'))['bgmtl_arm']


class WallpaperSyncTests(unittest.TestCase):
    def test_only_armed_opt_in_creates_marker(self):
        for arm, sync in [('0', '1'), ('1', '0'), ('1', '1')]:
            with self.subTest(arm=arm, sync=sync), tempfile.TemporaryDirectory() as tmp, \
                    patch.dict(os.environ, RENEGADE_BGMTL_ARM=arm, RENEGADE_BGMTL_SYNC=sync):
                bgmtl_arm(tmp)
                marker = Path(tmp, 'private/var/tmp/bgmtl.sync')
                self.assertEqual(marker.exists(), arm == sync == '1')
                if marker.exists():
                    marker.write_bytes(b'keep')
                    bgmtl_arm(tmp)
                    self.assertEqual(marker.read_bytes(), b'keep')


if __name__ == '__main__':
    unittest.main()
