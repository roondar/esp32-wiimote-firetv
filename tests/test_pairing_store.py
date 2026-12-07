import hashlib
import os
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch, Mock

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from pairing_store import load_pairing, save_pairing
from provision import HOST, prepare_connection

CERT = b"test certificate"
TOKEN = "test-token"

class PairingTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.path = Path(self.tmp.name) / "private" / "pairing.json"

    def test_roundtrip(self):
        self.assertIsNone(load_pairing(HOST, self.path))
        save_pairing(HOST, CERT, TOKEN, self.path)
        self.assertEqual(load_pairing(HOST, self.path), (CERT, TOKEN))
        if os.name == "posix":
            self.assertEqual(self.path.stat().st_mode & 0o777, 0o600)
            self.assertEqual(self.path.parent.stat().st_mode & 0o777, 0o700)

    def test_wrong_host(self):
        save_pairing(HOST, CERT, TOKEN, self.path)
        with self.assertRaises(ValueError):
            load_pairing("192.0.2.1", self.path)

    def test_reuse(self):
        save_pairing(HOST, CERT, TOKEN, self.path)
        with patch("provision.capture_cert_with_wake", return_value=CERT), patch("provision.PinnedConnection") as conn, patch("provision.request", return_value=(200, b"{}")) as req, patch("builtins.input") as prompt:
            self.assertEqual(prepare_connection(path=self.path), (conn.return_value, CERT, TOKEN))
            req.assert_called_once_with(conn.return_value, "GET", "/v1/FireTV/status", TOKEN)
            prompt.assert_not_called()

    def test_rejected_token(self):
        save_pairing(HOST, CERT, TOKEN, self.path)
        with patch("provision.capture_cert_with_wake", return_value=CERT), patch("provision.PinnedConnection"), patch("provision.request", return_value=(401, b"")):
            self.assertIsNone(prepare_connection(path=self.path)[2])
        self.assertEqual(load_pairing(HOST, self.path), (CERT, TOKEN))

    def test_network_error_preserves_pairing(self):
        save_pairing(HOST, CERT, TOKEN, self.path)
        with patch("provision.capture_cert_with_wake", return_value=CERT), patch("provision.PinnedConnection"), patch("provision.request", side_effect=OSError()):
            with self.assertRaises(OSError):
                prepare_connection(path=self.path)
        self.assertEqual(load_pairing(HOST, self.path), (CERT, TOKEN))

    def test_changed_cert_refused(self):
        save_pairing(HOST, CERT, TOKEN, self.path)
        with patch("provision.capture_cert_with_wake", return_value=b"changed"), patch("provision.PinnedConnection") as conn:
            with self.assertRaises(SystemExit):
                prepare_connection(path=self.path)
            conn.assert_not_called()

    def test_explicit_repair(self):
        save_pairing(HOST, CERT, TOKEN, self.path)
        with patch("provision.capture_cert_with_wake", return_value=CERT), patch("provision.PinnedConnection"), patch("provision.request") as req:
            self.assertIsNone(prepare_connection(True, self.path)[2])
            req.assert_not_called()

    def test_first_pairing_approval(self):
        with patch("provision.capture_cert_with_wake", return_value=CERT), patch("provision.PinnedConnection"), patch("builtins.input", return_value=hashlib.sha256(CERT).hexdigest()[-12:]):
            self.assertIsNone(prepare_connection(path=self.path)[2])
        self.assertFalse(self.path.exists())

if __name__ == "__main__":
    unittest.main()
