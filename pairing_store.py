"""Local pairing credentials, shared by the PC tools. Never part of the firmware."""
import base64
import hashlib
import json
import os
from pathlib import Path
import stat
import tempfile

DEFAULT_PATH = Path.home() / ".config" / "wiimote-firetv" / "pairing.json"
MAX_SIZE = 16384


def load_pairing(host, path=DEFAULT_PATH):
    path = Path(path)
    try:
        fd = os.open(path, os.O_RDONLY | getattr(os, "O_NOFOLLOW", 0) | getattr(os, "O_NONBLOCK", 0))
    except FileNotFoundError:
        return None
    with os.fdopen(fd, "rb") as stream:
        info = os.fstat(stream.fileno())
        if not stat.S_ISREG(info.st_mode):
            raise ValueError("Pairing file must be a regular file")
        if os.name == "posix" and (info.st_uid != os.getuid() or info.st_mode & 0o077):
            raise ValueError("Pairing file must be owned by this user with mode 0600")
        raw = stream.read(MAX_SIZE + 1)
    if len(raw) > MAX_SIZE:
        raise ValueError("Pairing file too large")
    data = json.loads(raw)
    if not isinstance(data, dict) or data.get("version") != 1 or data.get("host") != host:
        raise ValueError("Invalid pairing record or unexpected Fire TV address")
    token = data.get("token")
    encoded = data.get("certificate")
    if not isinstance(token, str) or not token or len(token.encode()) > 512 or any(ord(c) < 33 or ord(c) > 126 for c in token):
        raise ValueError("Invalid saved token")
    if not isinstance(encoded, str):
        raise ValueError("Invalid saved certificate")
    cert = base64.b64decode(encoded, validate=True)
    if not cert or hashlib.sha256(cert).hexdigest() != data.get("fingerprint"):
        raise ValueError("Saved certificate fingerprint mismatch")
    return cert, token


def save_pairing(host, cert, token, path=DEFAULT_PATH):
    path = Path(path)
    if not isinstance(cert, bytes) or not cert or len(cert) > 8192:
        raise ValueError("Invalid certificate")
    if not isinstance(token, str) or not token or len(token.encode()) > 512 or any(ord(c) < 33 or ord(c) > 126 for c in token):
        raise ValueError("Invalid token")
    path.parent.mkdir(mode=0o700, parents=True, exist_ok=True)
    if os.name == "posix":
        info = path.parent.stat()
        if info.st_uid != os.getuid() or info.st_mode & 0o077:
            raise ValueError("Pairing directory must be owned by this user with mode 0700")
    payload = json.dumps({
        "version": 1, "host": host, "certificate": base64.b64encode(cert).decode("ascii"),
        "fingerprint": hashlib.sha256(cert).hexdigest(), "token": token,
    }).encode()
    fd, temporary = tempfile.mkstemp(prefix=".pairing-", dir=path.parent)
    try:
        with os.fdopen(fd, "wb") as stream:
            stream.write(payload)
            stream.flush()
            os.fsync(stream.fileno())
        os.replace(temporary, path)
    finally:
        if os.path.exists(temporary):
            os.unlink(temporary)
