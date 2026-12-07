import pathlib
import sys
import unittest
from unittest.mock import Mock, patch

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1]))
from web_remote import Remote

class WebRemoteTests(unittest.TestCase):
    def setUp(self):
        self.remote = Remote(Mock())
        self.remote.token = "test-token"
        self.remote.send = Mock(return_value=(b"{}", 42))

    def test_tap(self):
        result = self.remote.dispatch({"operation":"key","key":"a"})
        self.remote.send.assert_called_once_with("/v1/FireTV?action=select", token="test-token")
        self.assertEqual(result["ms"], 42)

    @patch("web_remote.time.sleep")
    def test_hold(self, sleep):
        result = self.remote.dispatch({"operation":"key","key":"right","mode":"hold"})
        self.assertEqual(self.remote.send.call_count, 2)
        self.assertEqual(self.remote.send.call_args_list[0].args[1], {"keyActionType":"keyDown"})
        self.assertEqual(self.remote.send.call_args_list[1].args[1], {"keyActionType":"keyUp"})
        sleep.assert_called_once_with(0.8)
        self.assertIsNone(self.remote.pending_release)
        self.assertEqual(result["up_ms"], 42)

    def test_release_on_failed_down(self):
        self.remote.send.side_effect = [OSError(), (b"{}",42)]
        with self.assertRaises(OSError):
            self.remote.dispatch({"operation":"key","key":"left","mode":"native"})
        self.assertEqual(self.remote.send.call_count, 2)
        self.assertIsNone(self.remote.pending_release)

    def test_failed_release_blocks_commands(self):
        self.remote.send.side_effect = [(b"{}",42), OSError()]
        with patch("web_remote.time.sleep"), self.assertRaises(OSError):
            self.remote.dispatch({"operation":"key","key":"left","mode":"native"})
        with self.assertRaises(RuntimeError):
            self.remote.dispatch({"operation":"key","key":"a"})

    def test_pairing(self):
        self.remote.token = None
        self.remote.persist = Mock()
        self.remote.send.side_effect = [(b'{"description":"test-token"}',42),(b"{}",42)]
        self.assertTrue(self.remote.dispatch({"operation":"verify","pin":"1234"})["paired"])
        self.assertEqual(self.remote.token, "test-token")
        self.remote.persist.assert_called_once_with("test-token")

    def test_invalid_key(self):
        with self.assertRaises(ValueError):
            self.remote.dispatch({"operation":"key","key":"unknown"})

if __name__ == "__main__":
    unittest.main()
