# v0.2.3 — Stable firmware

Promotes dev13, accepted by the owner on the bedroom Fire TV Stick 4K Max and classic ESP32 on 2026-12-08. No functional changes from the tested dev13 firmware.

## Changes since v0.2.2

- Persistent certificate-pinned HTTPS, read-only heartbeat and proactive connection warming. Warm key requests measured around 145 ms median during development; this is HTTP round-trip, not visible screen latency.
- Demand-only DIAL wake/recovery for refused or reset connections, with bounded service checks after uncertain activation. No automatic replay of ambiguous key requests.
- Wi-Fi and Bluetooth initialization overlap. Wi-Fi event diagnostics include BSSID, RSSI, channel and authentication reason. AUTO scans all channels; FAST is an opt-in alternative for installations using a controller-side AP lock.
- Persistent primary and optional secondary NTP configuration. No implicit public secondary.
- Native D-pad hold controls: HOLD ON, HOLD OFF, HOLD STATUS. The saved setting survives application updates; fresh provisioning defaults to off.
- GPIO2 active-high Wi-Fi status LED: 250 ms on/off while disconnected, off when connected. Board-specific pin/polarity can be overridden at build time.
- Extended protocol regression tests and boot/transport diagnostics.

## Upgrade

Use the attached SHA256SUMS to verify the binaries. Compare the partition table against the existing installation before flashing only wiimote_firetv.ino.bin at 0x10000. Keep the existing NVS and a verified flash backup. Do not erase the flash or reprovision solely for this update.

## Scope and limitations

Stable for the owner's tested bedroom configuration; other hardware, long-duration endurance, and all network failure scenarios have not been independently qualified. AUTO may choose a weaker AP; FAST does not enforce a BSSID. AP locking can prevent failover. Native keyUp cannot be guaranteed during a network or power outage. The firmware remains targeted at the configured bedroom Fire TV address; review the README before use.

Third-party notices and the pinned ESP32Wiimote license are included with the binaries. Personal noncommercial use; resolve the upstream licensing ambiguity before commercial distribution.
