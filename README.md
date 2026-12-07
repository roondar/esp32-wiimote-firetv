# WiiMote Direct — bedroom Fire TV (experimental v0.2.2-dev)

Standalone ESP32 firmware for a Nintendo Wii Remote and the bedroom Fire TV Stick 4K Max (AFTKA, Fire OS 7 / Android 9, reported build PS7713.5443N). The only command target is hard-coded to `192.168.1.56:8080`; DIAL activation uses the same IP on port 8009. Reserve this IP in DHCP. The living room is deliberately excluded. No Docker bridge, Home Assistant, ADB, Fire2MQTT, cloud control, web server, REST server, WebSocket server or OTA is required for daily operation. Wi-Fi and the Fire TV's local Lightning service are required. The optional MQTT client exposes diagnostics only, under a new device ID; it never emits remote button events.

## Status and dependencies

This is experimental source code. The previous firmware compiled successfully, and PC-based Lightning and SmartTube navigation were validated on the bedroom device. The new firmware build must pass CI and physical ESP32/TLS/SmartTube acceptance tests before it can be considered stable. The build pins Arduino ESP32 3.3.7, ESP32Wiimote commit `c32f008b961f73935c815f68fd2527eba95d6ed3`, and PubSubClient 2.8. The target is a classic ESP32-D0WDQ6 with 4 MB flash. No PSRAM is assumed. The upstream library's embedded HTTP and serial control are left disabled; their compiled code may still contribute to flash size. See NOTICE.md for licensing, particularly the upstream CC BY-NC notices conflicting with library metadata.

Lightning API behavior is based on [HMS FireTV protocol documentation](https://github.com/hms-homelab/hms-firetv#fire-tv-protocol) and [LightningClient.cpp](https://github.com/hms-homelab/hms-firetv/blob/master/src/clients/LightningClient.cpp). These are community implementations, not a guarantee of compatibility with this firmware or SmartTube.

## 1. PC-only preflight — no flash required

Use the Windows or Linux PC on the same LAN. Wake the bedroom Fire TV with the original remote and run:

```powershell
py provision.py
```

If the Lightning port refuses connections, the PC tool starts FireTVRemote once via DIAL (HTTP port 8009), then waits up to 10 seconds for HTTPS. This can wake the bedroom device. Each interactive HTTPS request uses a fresh certificate-verified connection; failed POST commands are not automatically replayed. The embedded firmware also supports demand-only DIAL activation; unlike the PC tool, it does not activate DIAL automatically on startup.

The tool obtains the server certificate without sending credentials, presents its SHA-256 fingerprint, and requires explicit first-use trust. Verify the fingerprint through a trusted observation of your own device where possible. A fingerprint observed only over the same LAN is trust on first use, not independently authenticated identity. Subsequent PC HTTPS connections verify the certificate and exact fingerprint. The tested Fire TV presents a non-self-signed terminal certificate (`CA:FALSE`) and Amazon Turnstile intermediate/root certificates. The v0.2.2 firmware derives the expected SHA-256 digest from the existing provisioned leaf PEM and uses an ESP-IDF TLS configuration hook with Mbed TLS verification REQUIRED. Its verification callback rejects every different terminal certificate, even if otherwise CA-valid, and waives only the missing-PKI-trust-anchor flag. Other verification errors (including validity dates, usage and key constraints) remain fatal. Exact device pinning replaces hostname matching because the fixed IP is not in the certificate. The peer must prove possession of the private key during the same TLS handshake before any Lightning HTTP headers or token are sent. There is no insecure TLS fallback or automatic trust of a newly presented CA. This change addresses the observed `-0x2700` certificate verification failure; the fix still requires on-device validation. If validation fails (including an expired or incompatible certificate), stop and diagnose before deployment. An NTP server reachable from the ESP32 is required to validate TLS dates after cold boot.

The tool requests a PIN on the bedroom TV; enter the displayed PIN. It validates the returned client token through the status endpoint. Test commands interactively; the script never sends a remote action without an explicit input. The PC tools share a local pairing record at `~/.config/wiimote-firetv/pairing.json` (certificate, fingerprint, target IP and token). It is outside the Git repository, atomically replaced, and restricted to the current user on POSIX (directory 0700, file 0600). The token is not encrypted at rest; on Windows, access relies on the user profile ACL. Never copy or publish this file. Wi-Fi and MQTT passwords are not stored in this record. On startup, the saved certificate is checked and the token validated using the status endpoint. A valid token skips PIN pairing and fingerprint confirmation. HTTP 401/403 requests a new PIN; network errors do not erase the record or silently trigger re-pairing. Use `--repair` on either tool to explicitly pair again; a changed certificate requires this flag and explicit approval. The previous record is replaced only after successful pairing and status validation. Remove obsolete pairing entries in the Fire TV settings if desired.

Test `up/down/left/right/a/b/home/one/two` in SmartTube menus, during video playback with controls hidden, and with controls visible. Compare original Amazon remote behavior. Test `hold up`, `hold down`, `hold left`, `hold right` to verify native hold and release; if a release fails, stop and use the original remote to recover. Verify `plus` and `minus` only if you intend to use them; HDMI-CEC/TV volume is not guaranteed. Record both HTTP status/time and visible action. The script prints HTTP round-trip time, not end-to-end screen latency. A 2xx is not proof of action delivery. Do not proceed if directional navigation still fails in SmartTube.

## Mobile web remote (temporary PC-only test)

Run `python3 web_remote.py` from the repository root (Python standard library only). On the first run, approve the Fire TV certificate in the terminal, then open the private URL printed by the server on a phone connected to the same trusted LAN. Tap Display PIN on TV and enter the displayed PIN on the phone. The validated token is saved in the shared local pairing record. Subsequent runs reuse it automatically and show the controls immediately if the token is valid. The browser never receives the Fire TV token. A fresh temporary web access link is still generated on each server start. The random URL fragment grants access to the temporary remote; do not share it. Browser-to-PC HTTP is unencrypted, so use only a trusted LAN and never expose the port to the internet. The PC must stay awake. Ctrl+C stops the server. Default port 8765; override using `--port`, and optionally `--bind` with a private LAN address. Allow inbound TCP on that port only from your LAN if necessary.

Choose Standard tap, Native tap (keyDown/keyUp), or Native hold (fixed 800 ms) for directional commands. Compare all three during SmartTube playback. OK, Back, Home, Menu and experimental media/volume commands use standard taps. The screen reports HTTP timings, not visible latency. Commands are serialized without automatic replay; if a native key release fails, use Release pending key before continuing. This utility does not flash or change the ESP32.

## 2. Build and verify

Install Python 3, Git, and Arduino CLI. The build script downloads pinned dependencies and the toolchain. This requires internet access. On Windows:

```powershell
py build.py
```

On Linux: `python3 build.py`. Native tests: `python3 tests/test_protocol.py` (requires g++). Build also available via `.github/workflows/build.yml` in a repository with GitHub Actions enabled. Check output `dist/` and `SHA256SUMS`. The build validates the app partition size. Expect flash usage and heap consumption to be measured, not assumed; Wi-Fi + Classic Bluetooth + TLS is demanding on a 4 MB classic ESP32. Test MQTT off first. If the build or runtime fails, do not flash an unverified binary or weaken TLS settings.

## 3. Backup and flash

Keep stack 88 configuration, current WiiMote firmware, and Home Assistant automation unchanged until PC preflight succeeds. To test the same ESP32, stop the old bridge before disconnecting its USB cable, and disable `automation.wiimote_bedroom_fire_tv` before direct control tests to prevent duplicate commands. Keep a full 4 MB flash backup and save its hash. Use a known-good data cable, bootloader mode only if required. Example for the previously used Windows COM6 (verify the port and chip first):

```powershell
py -m pip install esptool pyserial
py -m esptool --chip esp32 --port COM6 flash-id
py -m esptool --chip esp32 --port COM6 read-flash 0x0 0x400000 wiimote-original-4mb.bin
Get-FileHash wiimote-original-4mb.bin -Algorithm SHA256
```

The full backup may contain credentials; store it privately. Use Arduino CLI upload with the same FQBN/partition as the build, or the generated merged binary at address 0x0 **only if** Arduino CLI emitted that exact merged binary and its flash layout has been verified. A changed partition table requires bootloader and partition table as well as application; do not simply flash the app at 0x10000 over an unknown layout. Example Arduino CLI upload (from the project root after a successful build):

```powershell
arduino-cli upload --fqbn esp32:esp32:esp32:PartitionScheme=huge_app,FlashSize=4M --port COM6 --input-dir dist firmware/wiimote_firetv
```

Do not erase the entire flash unless necessary and explicitly authorized. Check serial logs at 115200 baud.

For an already provisioned v0.2.1 device, the v0.2.2 NVS record layout and magic are unchanged. Verify the installed partition table matches the new artifact and the application offset is 0x10000 before writing only `wiimote_firetv.ino.bin` at that address. Do not write the full merged image for this update: it can erase the saved NVS credentials. Keep a private verified backup. After reboot, expect `TLS: provisioned leaf SHA-256 pin loaded`, `TLS clock ready: utc=...`, and an HTTP 200 status response when Lightning is available. If validation fails, capture the TLS diagnostic and `STATUS` (which includes UTC epoch seconds), without sharing secrets.

## 4. Pair and provision

```powershell
py provision.py --port COM6
```

The tool reuses a valid saved pairing (or requests a PIN if needed) and runs interactive tests, then writes Wi-Fi credentials, certificate, Lightning token, NTP host and optional MQTT configuration directly over physical USB. No default password. Credentials live in NVS (not encrypted by default; physical flash access can expose them). No credential is printed by the firmware. Do not publish a configured flash image. A certificate change or rejected token requires fresh pairing/provisioning. Do not silently disable validation. `STATUS` via serial shows configured/Wi-Fi/Bluetooth/ready/heap state and UTC epoch seconds without credentials.

Leave MQTT broker blank for the first hardware test. After successful direct control, re-provision with MQTT details if desired. To enable native directional holds or volume only after the respective interactive test visibly passes:

```powershell
py provision.py --port COM6 --native-hold --volume
```

Native holds are off by default. Volume is off by default because control of the TV/sound system is not established. Pair the Wii Remote using 1+2 as with the old bridge. The code suppresses initial held buttons until released. The direct task validates the token before accepting presses. Each HTTPS request creates a fresh certificate-verified client, disables redirects and authorization retries, and closes the client after the request. Failed commands are not replayed. A passive status check is made at startup or after Wi-Fi recovery; it never triggers DIAL. When not ready, a fresh explicit enabled button press can trigger recovery: only a confirmed TCP refusal on port 8080 permits one DIAL POST on port 8009. No credentials are sent to DIAL. After activation, at most five bounded TCP probes are attempted before validating the token over HTTPS. Failed recovery attempts back off from one second to at most 30 seconds; presses during backoff are discarded. Each new physical press is preflighted with a bounded TCP probe before the HTTPS POST. A confirmed refusal before sending permits recovery of that same press. Once the service is available and the token is validated, the captured press can be delivered once as a standard tap (even in native-hold mode), provided it started fresh, is less than four seconds old, the Wii Remote is still connected, the connection generation is unchanged, and no newer recovery press superseded it. The press is consumed before attempting the POST; if the request then fails, it is never replayed. A timeout or other unavailable port does not trigger DIAL. A race between a successful TCP preflight and the subsequent HTTPS request may still lose a press; ambiguous HTTPS failures are not retried. Repeats and releases do not trigger DIAL. The additional TCP probe may add latency; measure it on hardware. DIAL may turn on the TV via HDMI-CEC. HTTP 401/403 or certificate verification flags stop further requests until the configuration is reviewed and the ESP32 is reprovisioned (or restarted after correcting the cause). HTTPS requests have a 1.2 s configured timeout; measured timings may differ.

## Mapping

| Wii Remote | Action | Default |
|---|---|---|
| D-pad | Directional navigation | Discrete presses, bounded repeat |
| A | Select | On |
| B | Back | On |
| Home | Home | On |
| One | Media play (toggle behavior unverified) | On |
| Two | Menu | On |
| Plus / Minus | Volume up/down | Off until verified |

Repeat begins after 400 ms, then every 220 ms at best; actual spacing depends on HTTPS round-trip. One repeating button at a time. Stop on release, Bluetooth loss, transport error, queue overflow or after 5 s; old presses are not replayed. A native keyDown is paired with keyUp and recovery retries only the release, never the press. During a Wi-Fi outage or power loss, the firmware cannot guarantee delivery of keyUp; keep native holds disabled unless tested. Native release recovery is held in RAM only. No fallback to ADB is automatic.

Optional MQTT diagnostic namespace `wiimote_direct/1/status/{connected,battery}` creates two new Home Assistant entities, not the existing 13. MQTT is unauthenticated only if explicitly configured with an anonymous broker; otherwise enter a username/password. MQTT transport is plain TCP on the trusted LAN, as for the original bridge. Direct commands remain independent of MQTT. No legacy button topics or discovery IDs are published, avoiding triggering the old automation.

## 5. Acceptance checklist

- Compile successfully for the exact board; verify app size and SHA-256.
- Check free heap, minimum free heap and Bluetooth reliability while TLS is active; confirm no allocation failures, restarts or watchdog resets.
- Confirm 11 physical buttons (including volume only if supported), menu and SmartTube playback behavior; at least 30 taps per direction and 10 rapid sequences, no missed/duplicate visible actions.
- Measure HTTP timing and visible end-to-end latency separately. Target <100 ms visible latency, not a verified result.
- Test long press, release, Wiimote disconnect, Wi-Fi outage and recovery, with default discrete repeat before native holds. Confirm no stale events or stuck key. Verify passive startup does not wake the TV, a refused Lightning port permits DIAL only on a fresh press, timeouts do not activate DIAL, and an unsent wake press is delivered once only after successful validation, with no replay on ambiguous errors, disconnect, expiration or superseding demand. Verify rejected tokens and certificate changes fail closed. Test power-cycle only with user approval.
- Verify standalone control while Home Assistant and MQTT are not involved, without restarting production services.
- If MQTT enabled, verify two diagnostic entities and independent control during broker disconnect. Ensure no old automation receives direct button events.
- Do not retire stack 88 or uninstall Fire2MQTT until the new setup passes. Keep original remote available.

## Rollback

Stop the direct test; if native keyDown was active, release it or use the original remote to recover. Restore the verified complete flash backup using esptool at address 0x0, after verifying the chip/port and backup hash:

```powershell
py -m esptool --chip esp32 --port COM6 write-flash 0x0 wiimote-original-4mb.bin
```

Reconnect the ESP32 to docker2, start stack 88 and re-enable `automation.wiimote_bedroom_fire_tv` after verifying original MQTT events. Remove the optional diagnostic discovery configurations only if desired; they do not overwrite existing entities. No Home Assistant or Fire TV restart is required by this procedure. The original MQTT-only source package remains a separate fallback.
