#!/usr/bin/env python3
import pathlib
import subprocess
import tempfile
import sys
import unittest
ROOT = pathlib.Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
from provision import encode_config, ACTIONS, HOST

class Tests(unittest.TestCase):
    def test_native(self):
        with tempfile.TemporaryDirectory() as d:
            out = pathlib.Path(d) / "test"
            subprocess.run(["g++", "-std=c++17", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "firmware/wiimote_firetv"), str(ROOT / "tests/test_protocol.cpp"), "-o", str(out)], check=True)
            subprocess.run([str(out)], check=True)
    def test_config(self):
        fields = ["ssid", "pass", "token", "cert", "ntp", "", "", "1883", "", "0", "0"]
        self.assertEqual(encode_config(fields).count(b"\t"), 11)
        self.assertTrue(encode_config(fields).endswith(b"\n"))
        fields[0] = "bad\tssid"
        with self.assertRaises(ValueError):
            encode_config(fields)
        fields[0] = "x"*33
        with self.assertRaises(ValueError):
            encode_config(fields)
    def test_target(self):
        self.assertEqual(HOST, "192.168.1.56")
        self.assertEqual(len(ACTIONS), 10)
        self.assertEqual(ACTIONS["two"], "menu")

if __name__ == "__main__":
    unittest.main()
