#!/usr/bin/env python3
"""Validate missing-driver reporting separately from modem service discovery."""
import importlib.util
from pathlib import Path
import unittest

spec = importlib.util.spec_from_file_location("gps_status", Path(__file__).with_name("gps-status.py"))
module = importlib.util.module_from_spec(spec)
spec.loader.exec_module(module)


class SnapshotTests(unittest.TestCase):
    def test_node_zero_is_valid(self):
        result = module.parse_snapshot("format=1 peer_known=1 peer=0 overflowed=0\n"
                                       "service=16 version=2 instance=0 node=0 port=25\n")
        self.assertTrue(result["peer_known"])
        self.assertTrue(result["loc_service_announced"])
        self.assertFalse(result["gnss_fix_verified"])

    def test_wifi_service_is_not_gps(self):
        result = module.parse_snapshot("format=1 peer_known=1 peer=0 overflowed=0\n"
                                       "service=69 version=1 instance=0 node=0 port=20\n")
        self.assertFalse(result["loc_service_announced"])

    def test_no_peer_is_not_failed_fix(self):
        result = module.parse_snapshot("format=1 peer_known=0 peer=0 overflowed=0\n\0\n")
        self.assertFalse(result["peer_known"])
        self.assertEqual(result["services"], [])

    def test_errors_and_truncation_are_not_empty_service_lists(self):
        for text in ("sysctl: unknown oid 'kern.sweet_qrtr_services'", "", "format=2 peer_known=1 peer=0",
                     "format=1 peer_known=1 peer=0 overflowed=0\nservice=16 version=2",
                     "format=1 peer_known=1 peer=4294967296 overflowed=0"):
            with self.subTest(text=text), self.assertRaises(ValueError):
                module.parse_snapshot(text)

    def test_full_table(self):
        text = "format=1 peer_known=1 peer=4294967295 overflowed=0\n" + "".join(
            f"service={index} version=255 instance=16777215 node=4294967295 port=4294967295\n"
            for index in range(64))
        self.assertEqual(len(module.parse_snapshot(text)["services"]), 64)
        with self.assertRaises(ValueError):
            module.parse_snapshot(text + "service=100 version=1 instance=0 node=0 port=1\n")

    def test_overflow_does_not_establish_loc_absence(self):
        result = module.parse_snapshot("format=1 peer_known=1 peer=0 overflowed=1\n")
        self.assertIsNone(result["loc_service_announced"])
        self.assertTrue(result["catalog_overflowed"])
        result = module.parse_snapshot("format=1 peer_known=1 peer=0 overflowed=1\n"
                                       "service=16 version=2 instance=0 node=0 port=20\n")
        self.assertTrue(result["loc_service_announced"])


if __name__ == "__main__":
    unittest.main(verbosity=2)
