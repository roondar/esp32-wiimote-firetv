#!/usr/bin/env python3
"""Temporary LAN-only mobile remote for testing the bedroom Fire TV."""
import argparse
import hmac
import http.client
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import ipaddress
import json
from pathlib import Path
import re
import secrets
import socket
import threading
import time

from provision import ACTIONS, HOST, prepare_connection, request, require_ok
from pairing_store import save_pairing

DIRECTIONS = {"up", "down", "left", "right"}
COMMANDS = {**{k: "/v1/FireTV?action=" + v for k, v in ACTIONS.items()},
            "one": "/v1/media?action=play"}
PAGE = Path(__file__).with_name("web_remote.html")


class Remote:
    def __init__(self, conn, token=None, persist=None):
        self.conn = conn
        self.token = token
        self.persist = persist
        self.lock = threading.Lock()
        self.pending_release = None

    def send(self, path, body=None, token=None, method="POST"):
        start = time.monotonic()
        status, raw = request(self.conn, method, path, token, body)
        require_ok(status)
        return raw, round((time.monotonic() - start) * 1000)

    def dispatch(self, data):
        if not isinstance(data, dict):
            raise ValueError("Invalid request")
        operation = data.get("operation")
        if operation == "status":
            return {"paired": bool(self.token)}
        if operation == "pair":
            if self.pending_release:
                raise RuntimeError("Release the pending key before pairing")
            _, ms = self.send("/v1/FireTV/pin/display", {"friendlyName": "WiiMote Web Test"})
            return {"message": "PIN displayed on the Fire TV", "ms": ms}
        if operation == "verify":
            pin = data.get("pin")
            if not isinstance(pin, str) or not re.fullmatch(r"[0-9]{4}", pin):
                raise ValueError("Enter four digits")
            raw, ms = self.send("/v1/FireTV/pin/verify", {"pin": pin})
            result = json.loads(raw)
            token = result.get("description") if isinstance(result, dict) else None
            if not isinstance(token, str) or not token or token == "OK":
                raise ValueError("PIN rejected or pairing pending")
            self.send("/v1/FireTV/status", token=token, method="GET")
            if self.persist is not None:
                self.persist(token)
            self.token = token
            return {"paired": True, "message": "Paired and saved", "ms": ms}
        if not self.token:
            raise ValueError("Pair the Fire TV first")
        if operation == "release":
            if not self.pending_release:
                return {"message": "No pending key"}
            _, ms = self.send(self.pending_release, {"keyActionType": "keyUp"}, self.token)
            self.pending_release = None
            return {"message": "Key released", "ms": ms}
        if operation != "key":
            raise ValueError("Unknown operation")
        if self.pending_release:
            raise RuntimeError("Previous key release not confirmed; use Release pending key")
        key, mode = data.get("key"), data.get("mode", "tap")
        if not isinstance(key, str) or key not in COMMANDS:
            raise ValueError("Unknown key")
        if mode not in ("tap", "native", "hold"):
            raise ValueError("Unknown mode")
        path = COMMANDS[key]
        if mode == "tap":
            _, ms = self.send(path, token=self.token)
            return {"message": "HTTP 200-class: " + key, "ms": ms}
        if key not in DIRECTIONS:
            raise ValueError("Native test modes are for D-pad only")
        # Always attempt release, even if the server accepted keyDown but its
        # response was lost. Hold duration is bounded independently of the phone.
        self.pending_release = path
        down_ms = None
        try:
            _, down_ms = self.send(path, {"keyActionType": "keyDown"}, self.token)
            time.sleep(0.8 if mode == "hold" else 0.06)
        finally:
            _, up_ms = self.send(path, {"keyActionType": "keyUp"}, self.token)
            self.pending_release = None
        return {"message": key + " down/up accepted", "down_ms": down_ms, "up_ms": up_ms}


class Handler(BaseHTTPRequestHandler):
    def setup(self):
        super().setup()
        self.connection.settimeout(8)

    def log_message(self, *_):
        pass  # No PIN, token or URL logging.

    def reply(self, status, data, content_type="application/json"):
        if content_type == "application/json":
            data = json.dumps(data).encode()
        self.send_response(status)
        self.send_header("Content-Type", content_type)
        self.send_header("Content-Length", str(len(data)))
        self.send_header("Cache-Control", "no-store")
        self.send_header("Referrer-Policy", "no-referrer")
        self.send_header("X-Content-Type-Options", "nosniff")
        self.send_header("X-Frame-Options", "DENY")
        self.send_header("Content-Security-Policy", "default-src 'none'; script-src 'unsafe-inline'; style-src 'unsafe-inline'; connect-src 'self'; frame-ancestors 'none'; base-uri 'none'")
        self.end_headers()
        try:
            self.wfile.write(data)
        except OSError:
            pass

    def valid_host(self):
        return self.headers.get("Host") == self.server.authority

    def do_GET(self):
        if not self.valid_host():
            self.reply(403, {"error": "Invalid host"})
        elif self.path == "/":
            self.reply(200, PAGE.read_bytes(), "text/html; charset=utf-8")
        else:
            self.reply(404, {"error": "Not found"})

    def do_POST(self):
        if self.path != "/api":
            return self.reply(404, {"error": "Not found"})
        secret = self.headers.get("X-Remote-Key", "")
        if (not self.valid_host() or self.headers.get("Origin") != "http://" + self.server.authority
                or not hmac.compare_digest(secret.encode(), self.server.access_key.encode())):
            return self.reply(403, {"error": "Open the private link printed in the terminal"})
        if self.headers.get("Transfer-Encoding") or self.headers.get("Content-Type") != "application/json":
            return self.reply(400, {"error": "JSON required"})
        try:
            size = int(self.headers.get("Content-Length", "0"))
            if not 0 < size <= 1024:
                raise ValueError()
            data = json.loads(self.rfile.read(size))
        except (ValueError, OSError):
            return self.reply(400, {"error": "Invalid request"})
        remote = self.server.remote
        if not remote.lock.acquire(blocking=False):
            return self.reply(409, {"error": "Busy; wait for the previous command"})
        try:
            answer = remote.dispatch(data)
        except ValueError:
            return self.reply(400, {"error": "Invalid command, PIN rejected, or pairing required"})
        except (OSError, RuntimeError, http.client.HTTPException) as exc:
            print(f"Web remote request failed: {type(exc).__name__}", flush=True)
            return self.reply(502, {"error": "Fire TV request failed; delivery unknown. No automatic replay.",
                                    "pending_release": bool(remote.pending_release)})
        finally:
            remote.lock.release()
        self.reply(200, answer)


def lan_ip():
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as sock:
        sock.connect((HOST, 8080))
        return sock.getsockname()[0]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bind", default=None, help="Local LAN IPv4 address (default: route to bedroom Fire TV)")
    parser.add_argument("--port", type=int, default=8765)
    parser.add_argument("--repair", action="store_true", help="Request a new PIN; explicitly approve a changed certificate")
    args = parser.parse_args()
    address = args.bind or lan_ip()
    ip = ipaddress.IPv4Address(address)
    if not any(ip in ipaddress.IPv4Network(n) for n in ("10.0.0.0/8", "172.16.0.0/12", "192.168.0.0/16")):
        parser.error("Bind to a private LAN IPv4 address only")
    if not 1 <= args.port <= 65535:
        parser.error("Invalid port")
    conn, cert, token = prepare_connection(args.repair)
    conn.wake_on_refusal = True  # Explicit web operations only; no background wake or POST replay.
    remote = Remote(conn, token, persist=lambda new_token: save_pairing(HOST, cert, new_token))
    with ThreadingHTTPServer((address, args.port), Handler) as server:
        server.authority = f"{address}:{args.port}"
        server.access_key = secrets.token_urlsafe(24)
        server.remote = remote
        print("\nOpen this private link on your phone, on the same LAN:")
        print(f"http://{server.authority}/#{server.access_key}", flush=True)
        print("Temporary HTTP server: trusted LAN only, never port-forward. Ctrl+C to stop.")
        try:
            server.serve_forever()
        except KeyboardInterrupt:
            pass
        finally:
            # Do not close the shared client while a command is in flight.
            with remote.lock:
                if remote.pending_release:
                    try:
                        remote.dispatch({"operation": "release"})
                    except (OSError, RuntimeError, http.client.HTTPException):
                        print("Key release not confirmed; recover using original remote.")
                conn.close()


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, RuntimeError, http.client.HTTPException) as exc:
        raise SystemExit(f"Stopped: {type(exc).__name__}. Check LAN, Lightning service and certificate.") from None
