# WiiMote Direct — bedroom Fire TV (v0.2.3)

Standalone ESP32 firmware for a Nintendo Wii Remote and the bedroom Fire TV Stick 4K Max (AFTKA, Fire OS 7 / Android 9, reported build PS7713.5443N). The only command target is hard-coded to `192.168.1.56:8080`; DIAL activation uses the same IP on port 8009. Reserve this IP in DHCP. The living room is deliberately excluded. No Docker bridge, Home Assistant, ADB, Fire2MQTT, cloud control, web server, REST server, WebSocket server or OTA is required for daily operation. Wi-Fi and the Fire TV's local Lightning service are required. The optional MQTT client exposes diagnostics only, under a new device ID; it never emits remote button events.

## Status and dependencies

v0.2.3 promotes the dev13 firmware accepted by the owner on the bedroom ESP32/Fire TV setup on 2026-12-08. The dev13 CI passed all protocol, web remote and pairing-store tests and compiled successfully. The owner confirmed normal operation, including native D-pad hold; compatibility with other hardware and long-duration endurance are not independently established. The build pins Arduino ESP32 3.3.7, ESP32Wiimote commit `c32f008b961f73935c815f68fd2527eba95d6ed3`, and PubSubClient 2.8. The target is a classic ESP32-D0WDQ6 with 4 MB flash. No PSRAM is assumed. The upstream library's embedded HTTP and serial control are left disabled; their compiled code may still contribute to flash size. See NOTICE.md for licensing, particularly the upstream CC BY-NC notices conflicting with library metadata.

Lightning API behavior is based on [HMS FireTV protocol documentation](https://github.com/hms-homelab/hms-firetv#fire-tv-protocol) and [LightningClient.cpp](https://github.com/hms-homelab/hms-firetv/blob/master/src/clients/LightningClient.cpp). These are community implementations, not a guarantee of compatibility with this firmware or SmartTube.

## v0.2.3 release highlights

- Persistent pinned HTTPS with idle heartbeat, proactive read-only warming and no replay of ambiguous key requests.
- Demand-only DIAL recovery, including connection reset and incomplete activation responses.
- Parallel Wi-Fi/Bluetooth startup, AP diagnostics, AUTO and optional FAST scan policies.
- Configurable primary/secondary NTP without an implicit public secondary.
- Persistent native directional HOLD ON/OFF/STATUS commands.
- Nonblocking connection LED (GPIO2 active high by default).

Upgrade an existing v0.2.2/dev13 installation by flashing the application at 0x10000 only after verifying the checksums and matching partition table. Keep NVS and the original flash backup; no reprovisioning is needed. Release targets the tested bedroom setup, not every Fire TV or ESP32 board. The configured Wi-Fi mode remains unchanged. See NOTICE.md for third-party licensing.

## 1. PC-only preflight — no flash required

Use the Windows or Linux PC on the same LAN. Wake the bedroom Fire TV with the original remote and run:

```powershell
py provision.py
```

If the Lightning port refuses connections, the PC tool starts FireTVRemote once via DIAL (HTTP port 8009), then waits up to 10 seconds for HTTPS. This can wake the bedroom device. Each interactive HTTPS request uses a fresh certificate-verified connection; failed POST commands are not automatically replayed. The embedded firmware also supports demand-only DIAL activation; unlike the PC tool, it does not activate DIAL automatically on startup.

The tool obtains the server certificate without sending credentials, presents its SHA-256 fingerprint, and requires explicit first-use trust. Verify the fingerprint through a trusted observation of your own device where possible. A fingerprint observed only over the same LAN is trust on first use, not independently authenticated identity. Subsequent PC HTTPS connections verify the certificate and exact fingerprint. The tested Fire TV presents a non-self-signed terminal certificate (`CA:FALSE`) and Amazon Turnstile intermediate/root certificates. The v0.2.2 firmware derives the expected SHA-256 digest from the existing provisioned leaf PEM and uses an ESP-IDF TLS configuration hook with Mbed TLS verification REQUIRED. Its verification callback rejects every different terminal certificate, even if otherwise CA-valid, and waives only the missing-PKI-trust-anchor flag. Other verification errors (including validity dates, usage and key constraints) remain fatal. Exact device pinning replaces hostname matching because the fixed IP is not in the certificate. The peer must prove possession of the private key during the same TLS handshake before any Lightning HTTP headers or token are sent. There is no insecure TLS fallback or automatic trust of a newly presented CA. This change resolved the observed `-0x2700` certificate verification failure on the user's ESP32; physical SmartTube navigation was subsequently confirmed. The new performance changes still require hardware testing. If validation fails (including an expired or incompatible certificate), stop and diagnose before deployment. An NTP server reachable from the ESP32 is required to validate TLS dates after cold boot.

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

For an already provisioned v0.2.1 or v0.2.2 device, the v0.2.3 NVS record layout and magic are unchanged. Verify the installed partition table matches the new artifact and the application offset is 0x10000 before writing only `wiimote_firetv.ino.bin` at that address. Do not write the full merged image for this update: it can erase the saved NVS credentials. Keep a private verified backup. After reboot, expect `TLS: provisioned leaf SHA-256 pin loaded`, `TLS clock ready: utc=...`, and an HTTP 200 status response when Lightning is available. If validation fails, capture the TLS diagnostic and `STATUS` (which includes UTC epoch seconds), without sharing secrets.

## 4. Pair and provision

```powershell
py provision.py --port COM6
```

The tool reuses a valid saved pairing (or requests a PIN if needed) and runs interactive tests, then writes Wi-Fi credentials, certificate, Lightning token, NTP host and optional MQTT configuration directly over physical USB. No default password. Credentials live in NVS (not encrypted by default; physical flash access can expose them). No credential is printed by the firmware. Do not publish a configured flash image. A certificate change or rejected token requires fresh pairing/provisioning. Do not silently disable validation. `STATUS` via serial shows configured/Wi-Fi/Bluetooth/ready/heap state and UTC epoch seconds without credentials.

Leave MQTT broker blank for the first hardware test. After successful direct control, re-provision with MQTT details if desired. To enable native directional holds or volume only after the respective interactive test visibly passes:

```powershell
py provision.py --port COM6 --native-hold --volume
```

Native holds are off by default. Volume is off by default because control of the TV/sound system is not established. Pair the Wii Remote using 1+2 as with the old bridge. The code suppresses initial held buttons until released. The direct task validates the token before accepting presses. The default v0.2.3 mode reuses a single authenticated HTTPS client where the Fire TV permits HTTP keep-alive. The client is retained only after a fully consumed successful response, and released on failure or Wi-Fi/Bluetooth loss. There is no local idle timeout by default since dev3, intended for permanent USB power. TCP keep-alive is enabled (15 s idle, 5 s interval, 3 probes); this does not guarantee that the server retains the HTTP session. Dev4 enables a one-second idle status heartbeat and proactive HTTPS warming by default while the Wii Remote is connected. Maintenance never sends DIAL or key commands; a physical key captured during a proactive handshake may be delivered once after successful authorization. Redirects and authorization retries remain disabled. If the SDK enables TLS client session tickets, the same pinned client may also retain its own session across a clean server close; actual ticket support and resumption are not guaranteed. Failed commands are not replayed. A passive status check is made at startup or after Wi-Fi recovery; it never triggers DIAL. When not ready, a fresh explicit enabled button press can trigger recovery: a fresh TCP probe returning ECONNREFUSED or ECONNRESET on port 8080 permits one DIAL POST on port 8009. Dev5 adds ECONNRESET because this error was observed with the television turned off; it is not proof of standby. No credentials are sent to DIAL. Dev7 checks Lightning after a successful DIAL response or uncertain delivery (including ESP_ERR_HTTP_INCOMPLETE_DATA). It does not automatically repeat the DIAL POST. The firmware probes immediately and then up to five more times at 200 ms intervals, with a bounded 250 ms TCP probe timeout. A completed non-2xx response or a request that was never attempted ends that recovery attempt. A reopened port alone does not establish authorization: the pinned HTTPS status must still succeed. The physical key remains subject to the existing four-second age and generation checks. Background recovery attempts back off from one second to at most 30 seconds. Dev6 separates physical recovery from maintenance: physical attempts are throttled to one second after a failure, and the newest unsent physical press is retained for up to four seconds, subject to the same Bluetooth generation and explicit-demand checks. Background backoff cannot block a fresh physical recovery. Normal key presses no longer open an extra TCP probe socket. An explicit connection-stage refusal or reset on a known closed connection, without TLS verification errors and before any HTTP data is sent, permits recovery of that same press. The recovery path still probes the port before DIAL. Once the service is available and the token is validated, the captured press can be delivered once as a standard tap (even in native-hold mode), provided it is less than four seconds old, the Wii Remote is still connected, the connection generation is unchanged, and no newer recovery press superseded it. The press is consumed before attempting the POST; if the request then fails, it is never replayed. A timeout or other unavailable port does not trigger DIAL. An idle persistent socket may be closed unexpectedly by the Fire TV; the first affected press may be lost, and ambiguous HTTPS write/read failures are never retried. Repeats and releases do not trigger DIAL. DIAL may turn on the TV via HDMI-CEC. HTTP 401/403 or certificate verification flags stop further requests until the configuration is reviewed and the ESP32 is reprovisioned (or restarted after correcting the cause). HTTPS requests have a 1.2 s configured timeout; measured timings may differ.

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

## 5. Performance measurements (v0.2.3)

The measured v0.2.2 baseline on the physical ESP32 was 20 HTTP-successful key requests, approximately 1.82 s median (1.535–2.055 s), with 33.9 KiB minimum free heap. SmartTube navigation was visually confirmed. The dev2 hardware sample achieved 17/17 HTTP-successful key requests (15 warm, 2 cold), 175 ms median warm, 117–298 ms warm range, and 1.687/1.922 s cold. Minimum heap was 37 KiB. Dev3 eliminated the local idle timeout, but all three observed five-second heartbeat attempts failed at response-header retrieval; subsequent cold commands took 1.721–1.825 s. The exact server idle timeout remains unknown. Dev4 hardware logs showed successful one-second heartbeats and reused key requests around 145 ms median, plus a successful proactive reconnect after restart. With the television off, TCP reset prevented demand-only DIAL. Dev5 addresses that recovery path. Dev6 hardware logs confirm that a physical press triggers DIAL and Lightning subsequently becomes reachable, despite ESP_ERR_HTTP_INCOMPLETE_DATA from the activation request. A second press recovered HTTPS and was sent successfully in 117 ms. Dev7 addresses the incomplete-response handling; one-press recovery and actual TV wake via HDMI-CEC still need hardware confirmation.

CPU frequency is requested at 240 MHz and Wi-Fi power saving is disabled by default for latency; this may increase power consumption. The boot log reports the actual CPU frequency. The serial monitor accepts the following runtime-only commands (no NVS changes or reboot needed):

- `PERF REUSE`: enable HTTP keep-alive and SDK session cache if compiled in (default).
- `PERF FRESH`: use a fresh pinned HTTPS client per request, without the old per-key TCP probe.
- `PERF SLEEP OFF`: disable Wi-Fi power saving (default).
- `PERF SLEEP ON`: enable Wi-Fi power saving for comparison.
- `PERF IDLE 0`: no local idle timeout (default).
- `PERF IDLE 8`: restore the eight-second idle limit from dev2 for comparison.
- `PERF HEARTBEAT ON`: send a read-only status GET after one idle second on an authenticated connection (default). If the socket is lost, proactively warm HTTPS with a read-only status GET. Both require the Wii Remote to be connected, no held buttons, no pending release, and an empty command queue. Failed maintenance reconnects back off from one to thirty seconds. No background DIAL; the user can still send a key directly during maintenance backoff while authorized; a captured physical demand also takes priority over background recovery when unauthorized. A heartbeat or handshake already in progress may delay a key, and only the latest physical press captured in the disarmed recovery state may survive for up to four seconds. Ambiguous key deliveries are never retried. Background status requests may affect the Fire TV's standby behavior; verify on hardware.
- `PERF HEARTBEAT OFF`: disable background status GETs and proactive warming.

Changing reuse or Wi-Fi sleep mode closes the existing client; the next request may be cold. Idle and heartbeat changes do not force a close. To assess the server's own idle timeout, use `PERF REUSE`, `PERF IDLE 0`, `PERF HEARTBEAT OFF`, then compare the first press after 10 s, 60 s, 5 min and 30 min. For dev4, start with the default `PERF HEARTBEAT ON`; look for successful `PERF heartbeat` and `PERF warm` lines and compare first-press latency after idle. Disable heartbeat to repeat the control experiment. Verify no unintended TV wake, no lost/duplicated actions, and stable heap. TCP_NODELAY is not changed: the public ESP HTTP client API in the pinned SDK does not expose its socket. Record at least 30 individual taps in each mode, including consecutive and post-idle presses, and compare the median/p95 of warm and cold requests separately. The log includes `elapsed_ms`, `mode` (full, reused, new-no-leaf or not-connected), `connect_ms` (combined TCP/TLS), `send_ms`, `response_ms` (time from headers sent to first response header), `body_ms`, `queue_ms`, `heap`, `min_heap`, and `largest` (largest 8-bit heap block). Unavailable phases use -1. A new TLS handshake with no leaf callback is a possible resumed session, not proof of resumption. A reused connection with no new connection event is reported separately. These are HTTP/firmware timings, not visible screen latency. Compare the same physical button and SmartTube state, with MQTT and native holds disabled.

Keep the v0.2.2 application binary as the rollback baseline. If v0.2.3 loses commands, causes memory pressure or fails to improve latency, return to `PERF FRESH` for diagnosis or restore the verified v0.2.2 application at 0x10000 after confirming the partition table remains identical.

### Dev6 startup diagnostics

Wi-Fi association starts before Bluetooth initialization so the two can overlap. NTP starts when Wi-Fi first reports connected, using the existing provisioned server; no unverified LAN time server is assumed. The Bluetooth dependency and its reconnection settings remain unchanged until measurements identify a bottleneck. A pending physical press can survive initial network/clock setup or a background handshake for at most four seconds, and a failed physical recovery has a separate one-second throttle. One dev6 boot measured NVS at 25 ms, HCI start at 118 ms, Wi-Fi ready at 1729 ms, and clock ready at 6749 ms (5019 ms after NTP start). Local NTP could be evaluated separately if a reachable LAN server is confirmed. No NTP or Bluetooth changes are introduced in dev7.

Serial logs now report `BOOT nvs_ready_ms`, `wifi_start_ms`, `bt_init_start_ms`, `bt_init_done_ms`, `bt_hci_started_ms`, `wifi_ready_ms`, `ntp_start_ms`, `clock_ready_ms`, `BT connected`, and `BOOT ready_ms` (first armed state). They are uptime timestamps, not individual durations. `RECOVERY physical key` reports the age of a captured physical demand. Measure cold boots with the Fire TV on and off separately; a ready target below five seconds with the Fire TV already on is a goal, not a verified result. An in-progress synchronous HTTPS operation can still delay a new press.

### Dev9: serial NTP configuration with opt-in secondary

Open the correct USB serial port at 115200 baud with local echo and LF line endings, for example:

```bash
python3 -m serial.tools.miniterm /dev/ttyUSB1 115200 --echo --eol LF
```

- `NTP STATUS`: display the configured primary server, secondary server, Wi-Fi state, clock readiness and UTC epoch. It does not expose credentials or identify which server actually supplied the time.
- `NTP SET 192.168.1.252`: set the primary NTP server to a verified reachable LAN host (example). Hostnames and IPv4 addresses are accepted; URLs, port suffixes and malformed input are rejected. Only the NTP field of the existing NVS configuration changes. A successful changed value causes a reboot; an unchanged or invalid value does not.
- `NTP SET pool.ntp.org`: explicitly select the public primary server.
- `NTP SECONDARY SET <hostname-or-ipv4>`: optionally configure a secondary server of your choice.
- `NTP SECONDARY CLEAR`: remove the secondary server.

The secondary NTP server is empty by default. No public fallback is implicitly selected for a local primary. The secondary is stored in a separate NVS key, preserving the existing configuration layout and credentials; it survives reboot and compatible application-only updates. Setting or clearing a changed secondary restarts the ESP32; unchanged or invalid values do not. Changing the primary leaves the explicit secondary unchanged. `NTP STATUS` reports `secondary=none` when disabled. If a secondary is configured, its actual failover timing depends on the network and SDK. If none is configured and the primary is unreachable, initial clock synchronization may remain unavailable until the primary returns or is changed. No change to TLS verification, DIAL, heartbeat or NVS record layout. The local NTP server must be reachable over UDP 123. Check `BOOT clock_ready_ms` minus `BOOT ntp_start_ms` after reboot to measure the benefit. The firmware now explicitly reports unknown serial commands.

### Dev10: Wi-Fi startup diagnostics

Four dev9 cold boots with the local NTP primary (192.168.1.252, secondary disabled) showed Wi-Fi association plus IPv4 readiness delays of 18095, 1572, 18130 and 1615 ms measured from the existing Wi-Fi start marker. NTP synchronization took 679, 1279, 2899 and 2680 ms, respectively. All four initial HTTPS status requests succeeded. Two Wi-Fi delays clustered near 18 seconds; the existing 15-second manual reconnect is a hypothesis, not a confirmed cause.

Dev10 adds diagnostic logging without changing network policy:

- `WIFI event=begin` and `sta_start`: initial Wi-Fi setup.
- `WIFI event=associated`: association event timestamp, AP BSSID, channel and authentication mode.
- `WIFI event=got_ip`: IPv4 address acquisition event timestamp and address. The interval from association to IPv4 acquisition estimates DHCP delay with the current DHCP configuration.
- `WIFI event=disconnected`: numeric ESP-IDF reason and BSSID. `lost_ip` and `sta_stop` are also logged.
- `WIFI event=manual_retry` and `manual_retry_result`: identify the existing 15-second reconnect and whether the SDK accepted the request. Acceptance is not proof of connection.
- `WIFI STATUS`: read-only current link status, local IPv4, RSSI, channel, BSSID and authentication mode when available. The same information is logged on Wi-Fi readiness. No active scan or credential output.

Event timestamps are measured when the Arduino event callback runs, so task scheduling can introduce small delays. Compare multiple complete cold-boot logs with the Fire TV on and the Wii Remote disconnected for repeatability; the first successful HTTPS status is not the first armed state. Capture slow boots as well as fast ones. Automatic reconnection, manual retry interval, DHCP, Wi-Fi power saving policy and AP selection are unchanged. No BSSID lock or static address is introduced. NTP settings, TLS validation, DIAL recovery and NVS layout remain unchanged.

### Dev11: strongest matching AP

Three dev10 hardware boots used the same AP (channel 1, RSSI -76 to -77 dBm). Association took 680, 1703 and 10715 ms from boot; IPv4 acquisition followed 1035, 1606 and 1551 ms later. All three showed an initial reason 202 (AUTH_FAIL); one also showed reason 2 (AUTH_EXPIRE), another reason 204 (HANDSHAKE_TIMEOUT). These codes indicate authentication/handshake failures, not proof of an incorrect password or a specific RF cause. All ultimately connected and completed HTTPS status successfully.

Arduino-ESP32 3.3.7 defaults to WIFI_FAST_SCAN (first matching AP), with WIFI_CONNECT_AP_BY_SIGNAL sorting. Dev11 explicitly selects WIFI_ALL_CHANNEL_SCAN and WIFI_CONNECT_AP_BY_SIGNAL before WiFi.begin(), so the SDK scans all channels for the configured SSID and tries the strongest eligible AP first. This adds no separate application scan, no BSSID lock, no change to security requirements, and no periodic forced roaming. Full scanning may add initial latency; the SDK may try other matching APs if the first fails. Existing automatic reconnect and 15-second manual retry remain unchanged. Compare repeated cold boots and WIFI STATUS at the same physical location to validate AP choice, RSSI, authentication errors and end-to-end startup. Preserve dev10 for rollback.

### Dev12: native D-pad hold controls

The existing provisioned native-hold setting is retained across application updates. Fresh provisioning leaves native holds disabled unless explicitly enabled. After visibly testing native hold and release on the Fire TV, use the USB serial console:

- `HOLD STATUS`: report the current native hold mode and five-second safety limit.
- `HOLD ON`: enable native D-pad keyDown/keyUp for subsequent presses.
- `HOLD OFF`: revert to discrete ESP32-generated repeats for subsequent presses.

Changes persist in the existing NVS configuration record without reprovisioning or reboot. The mode is read for each new press; a change never cancels an outstanding native release or resets the current held key. Only the four directional buttons use native holds. The existing five-second limit, release recovery and no-replay rules remain in effect. `HOLD event=keyDown/keyUp` logs identify native transmission attempts, not confirmed screen actions; check the following HTTP result and visible behavior. Network or power loss can still prevent keyUp delivery. Test short taps, sustained direction, release, mode changes, and disconnect recovery; disable native hold if behavior is incorrect. A recovered wake press remains a standard tap.

### Dev13: Wi-Fi connection LED and optional fast scan

Dev11 hardware boots showed Wi-Fi readiness at 7822, 7259, 7244 and 7213 ms. The two observed APs were at approximately -57/-59 dBm (channel 6) and -79/-80 dBm (channel 1). The three complete boot logs showed no authentication failures, but full-channel scanning did not consistently select the strongest AP. The user confirmed that native D-pad hold works on the Fire TV with dev12.

For a stationary device, an AP lock configured by the network administrator on the UniFi controller is an alternative to implementing an application-specific scan/cache/roaming algorithm. Dev13 retains the dev11 all-channel signal-ranked scan as the default. The optional fast mode may reduce scanning delay when the controller restricts the device to an appropriate AP. It does not configure UniFi or enforce a particular BSSID; an AP lock can prevent connectivity if that AP is unavailable.

- `WIFI MODE FAST`: persist the SDK fast scan policy for the next reboot.
- `WIFI MODE AUTO`: restore the default all-channel scan policy for the next reboot.
- `WIFI MODE STATUS`: show configured and active policy and whether a reboot is required.

Mode changes do not restart the device or interrupt an active native hold. Reboot after releasing all buttons. The setting is stored separately in NVS; credentials, NTP, and the saved HOLD mode are unchanged. No explicit AP cache or new roaming algorithm is introduced in this revision.

The Wi-Fi status LED starts on and blinks at 2 Hz (250 ms on, 250 ms off) while Wi-Fi is not connected with an IPv4 address, turns off when connected, and resumes blinking if connectivity is lost. No blocking delays are added to the main loop. The LED defaults to GPIO2, active high, an assumption for common ESP32 development boards rather than a verified pinout of the user's exact board. Override `WIFI_STATUS_LED_PIN` and `WIFI_STATUS_LED_ACTIVE_HIGH` at build time for other boards; a negative pin disables the indicator. A power LED wired directly to supply cannot be controlled by firmware.

## 6. Acceptance checklist

- Compile successfully for the exact board; verify app size and SHA-256.
- Check free heap, minimum free heap, largest contiguous free block and Bluetooth reliability while TLS is active; confirm no allocation failures, restarts or watchdog resets. Verify keep-alive behavior, clean and unexpected server closes, idle expiry, mode changes, and no duplicate commands.
- Confirm 11 physical buttons (including volume only if supported), menu and SmartTube playback behavior; at least 30 taps per direction and 10 rapid sequences, no missed/duplicate visible actions.
- Measure HTTP timing and visible end-to-end latency separately. Target <100 ms visible latency, not a verified result.
- Test long press, release, Wiimote disconnect, Wi-Fi outage and recovery, with default discrete repeat before native holds. Confirm no stale events or stuck key. Verify passive startup does not wake the TV, a refused or reset Lightning port permits DIAL only on a fresh press, timeouts do not activate DIAL, and an unsent wake press is delivered once only after successful validation, with no replay on ambiguous errors, disconnect, expiration or superseding demand. Verify rejected tokens and certificate changes fail closed. Test power-cycle only with user approval.
- Verify standalone control while Home Assistant and MQTT are not involved, without restarting production services.
- If MQTT enabled, verify two diagnostic entities and independent control during broker disconnect. Ensure no old automation receives direct button events.
- Do not retire stack 88 or uninstall Fire2MQTT until the new setup passes. Keep original remote available.

## Rollback

Stop the direct test; if native keyDown was active, release it or use the original remote to recover. Restore the verified complete flash backup using esptool at address 0x0, after verifying the chip/port and backup hash:

```powershell
py -m esptool --chip esp32 --port COM6 write-flash 0x0 wiimote-original-4mb.bin
```

Reconnect the ESP32 to docker2, start stack 88 and re-enable `automation.wiimote_bedroom_fire_tv` after verifying original MQTT events. Remove the optional diagnostic discovery configurations only if desired; they do not overwrite existing entities. No Home Assistant or Fire TV restart is required by this procedure. The original MQTT-only source package remains a separate fallback.
