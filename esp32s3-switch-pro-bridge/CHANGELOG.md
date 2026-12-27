# Changelog

## 5.10.2 — 2026-12-27

- Add `rumble high <10..200>` to trim the high band of games that send their own HD rumble. The
  separately tuned macOS effects are not affected.

## 5.10.1 — 2026-12-27

- Play dull effects from macOS at 60 Hz. The macOS driver sends 175 Hz for dull and 186 Hz for sharp
  effects, which feel the same. Pitch and strength were chosen by the owner on hardware.

## 5.10.0 — 2026-12-27

The owner confirmed on hardware that both motors play and that strength ramps are smooth.

HD rumble:

- Convert pitch between the two controllers' formats. The raw Switch Pro codes were sent unchanged,
  so 160 Hz / 320 Hz effects played at about 16 Hz / 63 Hz.
- Convert loudness with the documented amplitude curves. The low band never reached zero (25 %
  instead) and stopped at 45 %.
- Play three 5 ms steps per packet and give every host change its own step, so short taps stay short.
- Limit both bands of a motor together, keeping their balance.
- Add `rumble strength <10..200>`, and a self test that plays each motor and band in turn.

Cleanup, about half the previous source size, with identical input reports:

- Remove the unused probes, statistics and motion parsing, the Switch 2 bulk emulation and the
  Manager control channel (USB vendor interface, HID feature report, `docs/manager_control_protocol.md`).
- Remove the `raw debug`, `start` and `stop` console commands.

## 5.9.16 — 2026-12-27

Targets uneven input during longer play sessions. The owner reports that the stutter is gone after
a first short test.

- Forward each BLE report to USB as it arrives, instead of sampling it with an unrelated 16 ms timer.
- Send rumble without holding the lock that input parsing needs, and drop rumble packets instead of
  queueing stale ones when the BLE buffers back up.
- Send one stop burst when rumble ends, rather than repeating it for every neutral host frame.
- Move per-report logs to debug level, because UART output blocks the USB and rumble tasks.
- Restart the BLE link when setup takes over 15 s or established input is silent for over 5 s.
- Keep auto reconnect working after `ble disconnect` / `ble forget` is used while disconnected.

## 5.9.15 — 2026-10-10

Includes the 5.9.14 macOS analog-stick calibration fix and the release review hardening:

- Return complete Switch Pro calibration data and the proper subcommand ACKs; retain queued
  initialization replies until USB completion, retry failures, and count completed input reports.
- Validate HID lengths, SPI reply capacity and USB control-transfer direction; discard stale vendor
  replies when a USB session is reset.
- Isolate BLE reconnect callbacks with connection generations and schedule subscription work in
  the NimBLE host; synchronize calibration and avoid learning centers from diagnostic reads.
- Reject oversized console lines and targets, parse parameters strictly, escape JSON and report
  real operation / NVS errors.
- Synchronize configuration access, serialize NVS saves, and update runtime values only after
  a successful commit. Use the ESP-IDF application description as the firmware version source.
- Disable continuous diagnostic logs by default, preserve runtime DEBUG support, and use the
  UART console without a secondary native USB serial console.
- Recognize standard neutral rumble, forward the vibration fields in subcommand reports, and
  consume stop packets only after a successful BLE write from the same stop request.
- Add host regression coverage, release packaging, checksums and updated multilingual instructions.

The owner confirmed working buttons and sticks on **5.9.14**. **5.9.15 has not been flashed to
hardware**; build / host test evidence and remaining verification limits are in the
[release notes](docs/release-v5.9.15.md) and [audit record](docs/release-audit-v5.9.15.md).

## 5.9.14 — 2026-10-09 (local diagnostic build)

- Fixed the missing Switch Pro calibration parameters and incorrect device / SPI ACK types.
- Queued USB initialization replies and retried endpoint-busy, submission and completion failures.
- Added automatic axis and USB diagnostics during the macOS investigation.
- The project owner flashed this version and reported that both sticks and buttons worked.

## Earlier public source

The GitHub `main` baseline for this update is `dd7312505aace3ef12051aa33d0d70060a52921f`.
Its CMake project version is `5.9.8`; its console version string was `5.9.13`.
No GitHub tag or Release existed at the time of this review. Those strings do not establish
separate public release history.
