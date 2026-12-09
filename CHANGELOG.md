# Changelog

All notable changes to this project are documented here. The format follows
[Keep a Changelog](https://keepachangelog.com/en/1.1.0/). From 2026.12.07 on,
versions are release dates (`YYYY.MM.DD`, `.1`, `.2` for further releases
that day); before, they followed [Semantic Versioning](https://semver.org/).

## [2026.12.07] – 2026-12-07

### Added

- Support for the XHC WHB04B-6 wireless pendant (its USB dongle on the Z1's
  USB socket; off by default, switched on in the web UI's Maintenance tab):
  - The wheel jogs X, Y, Z or A (never B or C) only while the machine
    stands still and no job runs. Step mode: 0.001–1 mm per click.
    Continuous mode: smooth movement while the wheel turns, on the Carvera
    Community firmware, at 2–100 % of a top speed set in the web UI (300,
    600 or 1000 mm/min); small steps on Makera's firmware.
  - Start/Pause pauses and resumes a job or move; Stop halts the machine;
    Reset unlocks it after an Alarm; Fn + M-Home homes.
  - Fn + Feed± and Fn + Spindle± set the feed and spindle overrides; Fn +
    S-on/off starts (with a tool set) or stops the spindle.
  - The display shows the work position and, while Fn is held, feed,
    spindle speed and feed override.
  - Safety limits: at most 5 waiting clicks, a jog the machine holds back
    blocks the wheel until it has run, no jog past the upper limit, no
    override or spindle keys during spindle start/stop pauses or homing.
  - The web UI shows the pendant's state (keys, knobs, "switched off or out
    of range") and keeps the top speed.
- Install guide, docs/INSTALL.md: step by step, Wi-Fi setup,
  troubleshooting and the way back to stock.

### Changed

- Versions are now dates. Boards on 1.1.0 are offered 2026.12.07 as newer.
  Version comparison takes four parts, so a board on this version also
  recognises a second release of the same day.
- `flash.py restore` without a file finds this machine's stock backup itself
  and refuses another machine's backup (unless `--force`). `flash.py`
  checks that it talks to a Z1's chip (ESP32-S3, 16 MB) and that only one
  is connected, and a rerun after an interrupted install keeps open-z1's
  settings.

### Fixed

- A job just started now also holds back an update's rollback restart.
- A motion controller restart while many messages wait no longer leaves the
  firmware thinking a job runs (which blocked updates and the pendant).

## [1.1.0] – 2026-11-20

### Added

- Web UI firmware updates for both chips, fetched by the board from GitHub
  when Check is pressed: open-z1 for the Mainboard (Stable or Beta, signed,
  with rollback) and the motion controller's firmware (Makera's
  `lpc1768.bin` or the Carvera Community firmware's Z1 image, Stable or
  Beta). Each row also takes a file upload and refuses the other chip's
  files.
- Camera resolution selector (640×480, 1280×720, 1600×1200) and a full view
  in the web UI; the stream holds frames back adaptively while the app
  link is busy.

### Changed

- `flash.py` is reduced to install and restore: install backs up the full
  flash, copies stock's settings if stock is found and writes the firmware.
- The project is named open-z1: backups now go to `~/open-z1-backups`
  (before: `~/openz1-backups`; a stock backup made earlier stays there).
- The motion-controller update also takes a bare LPC1768 image.

## [1.0.0] – 2026-11-19

First public release. Summary of what the firmware does:

### Added

- Official Makera app support, unchanged app: UDP 3333 discovery, the framed
  TCP 2222 protocol (4 equal clients, one file transfer at a time), status
  relay with stock's appended fields, job playback from the SD card (play,
  pause, abort, goto, the machine's button restart), file transfer and
  listing, `config-get/-set/-restore`, `wlan` Wi-Fi commands, `sn-get`,
  `sys-time`, the camera stream on port 82.
- Serial number and usage counters from the stock NVS, as stock.
- Signed OTA (RSA-3072, app-level signature check, no eFuses written) with
  rollback; images are checked for board, flash layout and version.
- Web UI on port 80: status, statistics and graphs, job progress, camera
  snapshot, log, diagnostics, update upload, Stop and Pause; Host and Origin
  checks against cross-site requests and DNS rebinding.
- WPA2 setup hotspot for first-time Wi-Fi, serial number as password, only
  in the first 10 minutes after power-on, setup page only.
- SD card log in stock's format and place.
- Motion-controller (LPC1768) firmware update from Makera bundles
  (`/sd/firmware.bin`, `upgrade`, `upgrade cancel`); tested with the 1.1.2
  and 1.1.4 bundles.
- Public documentation: README, CHANGELOG, SECURITY; CI build.

### Changed

- The LPC firmware update follows stock's FIRM handshake: no automatic LPC
  resets, no retries, stock's frame size, every FIRM frame logged.
- FIRM frames use the LPC bootloader's CRC variant, which it requires.

### Removed

- Personal identifiers from the documentation.

## [0.3.0]

### Added

- Motion-controller firmware update from the app's Firmware Update page.
- Web UI v1: status, diagnostics, update upload, Stop and Pause; later
  system and machine statistics, job progress bar, history graphs, and a
  redesign.
- First-time setup hotspot and camera snapshots for the web UI.
- SD card log as stock; stock's alarm when the LPC goes silent.

## [0.2.0]

### Added

- Recovery of a file replaced during a power cut (`config.txt` never goes
  missing).
- Task watchdog on the LPC link; card-detect debounce; realtime bytes (`!`,
  `~`, halt) handled before any other work.
- Stock details: 0x91 refusal frames, the long-line limit, local `time`, the
  Z1 status LED, separate camera flip and mirror.

### Changed

- Job state is cleared when the LPC resets mid-job; no button restart during
  an OTA.
- The LPC config load runs in its own task with a right-sized buffer.
- Code health: the app server split up, fixed protocol values as
  `#define`s, an eventfd wake-up, one housekeeping task.

## [0.1.0]

### Added

- Initial firmware: LPC link and keepalive, app protocol, discovery, files,
  jobs, config, Wi-Fi, camera, signed OTA with rollback.
- Z1 flash layout 3 with 4 MB app slots, and the one-time layout migration
  that keeps the stock NVS.
- Stock multi-client model; Z1 camera orientation; the LPC's config load
  served early after boot; firmware and `factory.ini` requests declined.
