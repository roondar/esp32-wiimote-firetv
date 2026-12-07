#!/usr/bin/env python3
"""Pair and test the bedroom Fire TV, then optionally provision the ESP32 via USB."""
import argparse
import getpass
import hashlib
import http.client
import json
import re
import socket
import ssl
import time

from pairing_store import DEFAULT_PATH, load_pairing, save_pairing

HOST = "192.168.1.56"
PORT = 8080
DIAL_PORT = 8009
API_KEY = "0987654321"  # Fixed public Lightning protocol identifier, not a credential.
ACTIONS = {"up": "dpad_up", "down": "dpad_down", "left": "dpad_left", "right": "dpad_right",
           "a": "select", "b": "back", "home": "home", "two": "menu", "plus": "volume_up", "minus": "volume_down"}


def capture_cert():
    # No HTTP request or secret is transmitted until the certificate is trusted.
    context = ssl.SSLContext(ssl.PROTOCOL_TLS_CLIENT)
    context.check_hostname = False
    context.verify_mode = ssl.CERT_NONE
    with socket.create_connection((HOST, PORT), timeout=5) as raw:
        with context.wrap_socket(raw, server_hostname=HOST) as tls:
            return tls.getpeercert(binary_form=True)


def capture_cert_with_wake():
    """Start the FireTVRemote service once if its HTTPS port is closed."""
    try:
        return capture_cert()
    except ConnectionRefusedError:
        print("Lightning port closed; starting FireTVRemote via DIAL.")
    conn = http.client.HTTPConnection(HOST, DIAL_PORT, timeout=3)
    try:
        conn.request("POST", "/apps/FireTVRemote", body=b"", headers={"Connection": "close"})
        response = conn.getresponse()
        print(f"DIAL start: HTTP {response.status}")
        require_ok(response.status)
    finally:
        # Some DIAL responses have no Content-Length. Do not wait for a body.
        conn.close()
    deadline = time.monotonic() + 10
    while True:
        try:
            return capture_cert()
        except ConnectionRefusedError:
            if time.monotonic() >= deadline:
                raise
            time.sleep(0.5)


class PinnedConnection(http.client.HTTPSConnection):
    def __init__(self, cert):
        self.wake_on_refusal = False
        self.digest = hashlib.sha256(cert).digest()
        context = ssl.SSLContext(ssl.PROTOCOL_TLS_CLIENT)
        context.check_hostname = False  # Fixed IP plus explicit certificate trust and fingerprint.
        context.load_verify_locations(cadata=ssl.DER_cert_to_PEM_cert(cert))
        if hasattr(ssl, "VERIFY_X509_PARTIAL_CHAIN"):
            context.verify_flags |= ssl.VERIFY_X509_PARTIAL_CHAIN
        super().__init__(HOST, PORT, context=context, timeout=3)

    def connect(self):
        try:
            super().connect()
        except ConnectionRefusedError:
            # Keep HTTPConnection's in-flight request state intact: close()
            # would reset it before the first request can be transmitted.
            if not self.wake_on_refusal:
                raise
            # This failure happened before any HTTP request was transmitted.
            # Activate DIAL only on a fresh user-triggered connection refusal.
            cert = capture_cert_with_wake()
            if hashlib.sha256(cert).digest() != self.digest:
                raise ssl.SSLError("Fire TV certificate changed")
            super().connect()
        if hashlib.sha256(self.sock.getpeercert(binary_form=True)).digest() != self.digest:
            self.close()
            raise ssl.SSLError("Fire TV certificate changed")


def request(conn, method, path, token=None, body=None):
    headers = {"X-Api-Key": API_KEY, "Content-Type": "application/json; charset=utf-8", "Connection": "close"}
    if token:
        headers["X-Client-Token"] = token
    data = json.dumps(body, separators=(",", ":")).encode() if body is not None else (b"" if method == "POST" else None)
    start = time.monotonic()
    # The Fire TV may silently close an idle HTTP connection while the user
    # enters the PIN or chooses a command. Force a new pinned TLS connection.
    # Do not retry POST automatically: the server may have applied the action.
    conn.close()
    try:
        conn.request(method, path, body=data, headers=headers)
        response = conn.getresponse()
        raw = response.read(8193)
        if len(raw) > 8192:
            raise RuntimeError("Unexpected oversized response")
        print(f"{method} {path}: HTTP {response.status}, {(time.monotonic()-start)*1000:.0f} ms")
        return response.status, raw
    except (OSError, http.client.HTTPException) as exc:
        print(f"{method} {path}: {type(exc).__name__}; request not replayed.", flush=True)
        raise
    finally:
        conn.close()


def require_ok(status):
    if not 200 <= status < 300:
        raise RuntimeError(f"Fire TV rejected the request (HTTP {status})")


def prepare_connection(repair=False, path=DEFAULT_PATH):
    """Reuse a pinned certificate and a validated token, without silent trust changes."""
    saved = load_pairing(HOST, path)
    cert = capture_cert_with_wake()
    fingerprint = hashlib.sha256(cert).hexdigest()
    if saved and saved[0] != cert and not repair:
        raise SystemExit("Fire TV certificate changed. Verify its identity and run with --repair to approve the new certificate.")
    if not saved or saved[0] != cert:
        print("Observed certificate SHA-256:", fingerprint)
        print("Verify this fingerprint against your trusted device observation.")
        if input("Trust this exact certificate? Type its last 12 hex digits: ").strip().lower() != fingerprint[-12:]:
            raise SystemExit("Certificate not trusted")
    conn = PinnedConnection(cert)
    if saved and not repair:
        try:
            status, _ = request(conn, "GET", "/v1/FireTV/status", saved[1])
            if status in (401, 403):
                print("Saved token rejected; a new PIN is required.")
            else:
                require_ok(status)
                print("Saved pairing validated; no PIN required.")
                return conn, cert, saved[1]
        except BaseException:
            conn.close()
            raise
    return conn, cert, None


def pair(conn):
    input("Wake the bedroom Fire TV using its original remote, then press Enter to display a pairing PIN.")
    status, _ = request(conn, "POST", "/v1/FireTV/pin/display", body={"friendlyName": "WiiMote Direct"})
    require_ok(status)
    for _ in range(3):
        pin = getpass.getpass("PIN shown on the bedroom Fire TV (blank to cancel): ")
        if not pin:
            raise SystemExit("Cancelled")
        if not re.fullmatch(r"[0-9]{4}", pin):
            print("Expected four digits")
            continue
        status, raw = request(conn, "POST", "/v1/FireTV/pin/verify", body={"pin": pin})
        require_ok(status)
        result = json.loads(raw)
        token = result.get("description", "")
        if token and token != "OK" and isinstance(token, str):
            status, _ = request(conn, "GET", "/v1/FireTV/status", token)
            require_ok(status)
            return token
        print("PIN rejected or pairing still pending; check the TV before retrying.")
    raise SystemExit("Pairing not completed")


def test_commands(conn, token):
    print("\nInteractive test: use SmartTube menus, then start a video and test with controls hidden and visible.")
    print("Commands: up/down/left/right/a/b/home/one/two/plus/minus, hold up/down/left/right, done.")
    print("Only commands you type are sent. HTTP success does not prove a visible action.")
    while True:
        cmd = input("Test command: ").strip().lower()
        if cmd in ("ok", "select"):
            cmd = "a"
        if cmd == "done":
            return
        if cmd == "one":
            request(conn, "POST", "/v1/media?action=play", token)
        elif cmd in ACTIONS:
            request(conn, "POST", "/v1/FireTV?action=" + ACTIONS[cmd], token)
        elif cmd in ("hold up", "hold down", "hold left", "hold right"):
            path = "/v1/FireTV?action=" + ACTIONS[cmd[5:]]
            try:
                request(conn, "POST", path, token, {"keyActionType": "keyDown"})
                time.sleep(0.8)
            finally:
                # Even a timed-out keyDown may have reached the device.
                status, _ = request(conn, "POST", path, token, {"keyActionType": "keyUp"})
                require_ok(status)
        else:
            print("Unknown command")


def encode_config(fields):
    limits = [32, 64, 512, 4096, 127, 127, 64, 5, 128, 1, 1]
    if len(fields) != len(limits) or any(len(f.encode()) > limit or any(c in f for c in "\t\r\n\x00") for f, limit in zip(fields, limits)):
        raise ValueError("Invalid configuration length or control character")
    data = ("SET\t" + "\t".join(fields) + "\n").encode()
    if len(data) >= 6144:
        raise ValueError("Configuration exceeds serial buffer")
    return data


def provision(port, cert, token, native_hold, volume):
    import serial
    if input("Confirm the ESP32 has the NEW direct firmware and old automation/bridge will not send duplicate commands (type YES): ") != "YES":
        raise SystemExit("Cancelled")
    ssid = input("2.4 GHz Wi-Fi SSID: ")
    wifi_password = getpass.getpass("Wi-Fi password: ")
    ntp = input("NTP server [pool.ntp.org, or your LAN NTP host]: ") or "pool.ntp.org"
    host = input("Optional diagnostic MQTT broker (blank disables MQTT): ")
    port_mqtt = int(input("MQTT port [1883]: ") or "1883") if host else 1883
    user = input("MQTT username (blank only if anonymous access is allowed): ") if host else ""
    password = getpass.getpass("MQTT password: ") if user else ""
    if not ssid or not 1 <= port_mqtt <= 65535:
        raise ValueError("Invalid Wi-Fi SSID or MQTT port")
    cert_line = ssl.DER_cert_to_PEM_cert(cert).replace("\n", "|")
    payload = encode_config([ssid, wifi_password, token, cert_line, ntp, host, user, str(port_mqtt), password, str(int(native_hold)), str(int(volume))])
    with serial.Serial(port, 115200, timeout=0.25, write_timeout=3) as ser:
        ser.dtr = False
        ser.rts = False
        time.sleep(2)
        ser.reset_input_buffer()
        for start in range(0, len(payload), 64):
            ser.write(payload[start:start+64])
            time.sleep(0.015)
        ser.flush()
        end = time.monotonic() + 10
        while time.monotonic() < end:
            line = ser.readline().decode(errors="replace").strip()
            if line.startswith("OK configuration saved"):
                print("Configuration saved. ESP32 restarting.")
                return
            if line.startswith("ERROR "):
                raise RuntimeError("Device rejected configuration")
        raise RuntimeError("No confirmation from ESP32; verify the firmware and serial port")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", help="Provision via COM6 or /dev/ttyUSB0 after pairing; omit for PC-only test")
    parser.add_argument("--native-hold", action="store_true", help="Enable native directional holds only after visible validation")
    parser.add_argument("--volume", action="store_true", help="Enable volume commands only after visible validation")
    parser.add_argument("--repair", action="store_true", help="Request a new PIN; explicitly approve a changed certificate")
    args = parser.parse_args()
    print(f"Target locked to bedroom Fire TV {HOST}:{PORT}. Wake it before continuing.")
    conn, cert, token = prepare_connection(args.repair)
    try:
        if token is None:
            token = pair(conn)
            save_pairing(HOST, cert, token)
            print("Pairing saved locally.")
        test_commands(conn, token)
        if args.port:
            if args.native_hold and input("Native hold visibly worked and released correctly? Type YES: ") != "YES":
                raise SystemExit("Run without --native-hold")
            if args.volume and input("Actual desired volume changed? Type YES: ") != "YES":
                raise SystemExit("Run without --volume")
            provision(args.port, cert, token, args.native_hold, args.volume)
        else:
            print("PC-only test complete. Pairing is saved locally.")
    finally:
        conn.close()


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, RuntimeError, http.client.HTTPException) as exc:
        # Avoid dumping request headers, response bodies, or credentials.
        raise SystemExit(f"Stopped: {type(exc).__name__}. Check reachability, certificate validity, pairing and serial setup.") from None
