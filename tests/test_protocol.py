#!/usr/bin/env python3
import pathlib
import subprocess
import tempfile
import sys
import unittest
import http.client
import hashlib
import ssl
from unittest.mock import Mock, patch, call
ROOT = pathlib.Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
from provision import encode_config, ACTIONS, HOST, request, capture_cert_with_wake, PinnedConnection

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

    def recovery_connection(self, enabled=True):
        conn = PinnedConnection.__new__(PinnedConnection)
        conn.digest = hashlib.sha256(b"cert").digest()
        conn.wake_on_refusal = enabled
        conn.sock = Mock()
        conn.sock.getpeercert.return_value = b"cert"
        conn.close = Mock()
        return conn

    @patch("provision.capture_cert_with_wake", return_value=b"cert")
    @patch("http.client.HTTPSConnection.connect", side_effect=[ConnectionRefusedError(), None])
    def test_web_recovers_before_transmission(self, connect, wake):
        conn = self.recovery_connection()
        conn.connect()
        wake.assert_called_once_with()
        self.assertEqual(connect.call_count, 2)

    @patch("provision.capture_cert_with_wake", return_value=b"changed")
    @patch("http.client.HTTPSConnection.connect", side_effect=ConnectionRefusedError())
    def test_web_recovery_rejects_changed_certificate(self, connect, wake):
        with self.assertRaises(ssl.SSLError):
            self.recovery_connection().connect()
        wake.assert_called_once_with()
        connect.assert_called_once_with()

    @patch("provision.capture_cert_with_wake")
    @patch("http.client.HTTPSConnection.connect", side_effect=TimeoutError())
    def test_web_timeout_does_not_activate_dial(self, connect, wake):
        with self.assertRaises(TimeoutError):
            self.recovery_connection().connect()
        wake.assert_not_called()
        connect.assert_called_once_with()

    @patch("provision.capture_cert_with_wake")
    @patch("http.client.HTTPSConnection.connect", side_effect=ConnectionRefusedError())
    def test_recovery_is_opt_in(self, connect, wake):
        with self.assertRaises(ConnectionRefusedError):
            self.recovery_connection(False).connect()
        wake.assert_not_called()
        connect.assert_called_once_with()

    def test_target(self):
        self.assertEqual(HOST, "192.168.1.56")
        self.assertEqual(len(ACTIONS), 10)
        self.assertEqual(ACTIONS["two"], "menu")

if __name__ == "__main__":
    unittest.main()
