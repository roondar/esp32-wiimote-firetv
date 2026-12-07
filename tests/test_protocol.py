#!/usr/bin/env python3
import pathlib
import subprocess
import tempfile
import sys
import unittest
import http.client
from unittest.mock import Mock, patch, call
ROOT = pathlib.Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
from provision import encode_config, ACTIONS, HOST, request, capture_cert_with_wake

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
    def test_request_uses_fresh_connection(self):
        conn = Mock()
        conn.getresponse.return_value.status = 200
        conn.getresponse.return_value.read.return_value = b"{}"
        self.assertEqual(request(conn, "POST", "/v1/FireTV/pin/display"), (200, b"{}"))
        self.assertEqual(conn.mock_calls[0], call.close())
        self.assertEqual(conn.mock_calls[-1], call.close())
        self.assertEqual(conn.request.call_args.kwargs["headers"]["Connection"], "close")

    def test_disconnected_post_is_not_replayed(self):
        conn = Mock()
        conn.getresponse.side_effect = http.client.RemoteDisconnected()
        with self.assertRaises(http.client.RemoteDisconnected):
            request(conn, "POST", "/v1/FireTV/pin/verify", body={"pin": "1234"})
        self.assertEqual(conn.request.call_count, 1)
        self.assertEqual(conn.close.call_count, 2)

    @patch("provision.http.client.HTTPConnection")
    @patch("provision.capture_cert", side_effect=[ConnectionRefusedError(), b"cert"])
    def test_wake_on_refused(self, capture, dial):
        dial.return_value.getresponse.return_value.status = 201
        self.assertEqual(capture_cert_with_wake(), b"cert")
        dial.assert_called_once_with(HOST, 8009, timeout=3)
        dial.return_value.request.assert_called_once_with("POST", "/apps/FireTVRemote", body=b"", headers={"Connection": "close"})
        dial.return_value.close.assert_called_once()
        self.assertEqual(capture.call_count, 2)

    @patch("provision.http.client.HTTPConnection")
    @patch("provision.capture_cert", return_value=b"cert")
    def test_no_wake_when_available(self, capture, dial):
        self.assertEqual(capture_cert_with_wake(), b"cert")
        dial.assert_not_called()

    def test_target(self):
        self.assertEqual(HOST, "192.168.1.56")
        self.assertEqual(len(ACTIONS), 10)
        self.assertEqual(ACTIONS["two"], "menu")

if __name__ == "__main__":
    unittest.main()
