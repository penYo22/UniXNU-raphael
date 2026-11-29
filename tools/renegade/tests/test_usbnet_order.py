"""Regression for USB diagnostics displacing an existing Internet uplink."""
import importlib.util
import os
from pathlib import Path
import plistlib
import sys
import tempfile
import unittest
from unittest import mock

HERE = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(HERE))
spec = importlib.util.spec_from_file_location('root_tweaks_order_test', HERE / 'root_tweaks18.py')
rt = importlib.util.module_from_spec(spec)
spec.loader.exec_module(rt)

USB = '5EE7C0DE-0000-4000-8000-0000000000E0'
WIFI = 'wifi-service'
OTHER = 'other-uplink'


class TestUSBOrder(unittest.TestCase):
    def generate(self, original):
        with tempfile.TemporaryDirectory() as directory:
            base = Path(directory) / 'private/var/preferences/SystemConfiguration'
            base.mkdir(parents=True)
            path = base / 'preferences.plist'
            prefs = {
                'CurrentSet': '/Sets/current',
                'NetworkServices': {WIFI: {'IPv4': {'ConfigMethod': 'DHCP'}, 'Marker': 'preserve'}},
                'Sets': {'current': {'Network': {'Global': {'IPv4': {'ServiceOrder': original}},
                                                 'Service': {WIFI: {'__LINK__': '/NetworkServices/' + WIFI}}}}},
            }
            path.write_bytes(plistlib.dumps(prefs))
            with mock.patch.object(os, 'chown'):
                rt.usbnet(directory)
                first = plistlib.loads(path.read_bytes())
                rt.usbnet(directory)
                self.assertEqual(first, plistlib.loads(path.read_bytes()))
            self.assertEqual(first['NetworkServices'][WIFI], prefs['NetworkServices'][WIFI])
            self.assertEqual(first['Sets']['current']['Network']['Service'][WIFI],
                             prefs['Sets']['current']['Network']['Service'][WIFI])
            return first['Sets']['current']['Network']['Global']['IPv4']['ServiceOrder']

    def test_existing_usb_precedes_wifi(self):
        self.assertEqual(self.generate([USB, WIFI, OTHER]), [WIFI, OTHER, USB])

    def test_new_usb_follows_existing_uplinks(self):
        self.assertEqual(self.generate([WIFI, OTHER]), [WIFI, OTHER, USB])

    def test_existing_uplink_order_is_preserved(self):
        self.assertEqual(self.generate([OTHER, WIFI, USB]), [OTHER, WIFI, USB])

    def test_duplicate_usb_entries_are_collapsed(self):
        self.assertEqual(self.generate([USB, WIFI, USB]), [WIFI, USB])

    def test_usb_only_remains_usable(self):
        self.assertEqual(self.generate([]), [USB])


if __name__ == '__main__':
    unittest.main()
