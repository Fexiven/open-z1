# open-z1

Open replacement firmware for the ESP32-S3 "Mainboard" of the Makera Z1.

It replaces only the Mainboard (Wi-Fi, app connection, SD card, camera,
updates). The motion controller keeps its own firmware (Makera's, or the
open Carvera Community firmware), and the official Makera app works
unchanged.

## Features

- Works with the official Makera app: connect, jobs, files, config, camera
- Web UI: machine state, job progress, statistics, camera, live log, Stop and Pause
- One-click updates from GitHub for both chips: open-z1 for the Mainboard
  (signed, with automatic rollback) and the motion controller's firmware
  (Makera or Carvera Community)
- Wi-Fi setup hotspot, protected with the machine's serial number
- Optional XHC WHB04B-6 wireless pendant: jog wheel, Start/Pause, Stop, Reset, homing,
  overrides and spindle on/off, with the position on its display

## Safety

- The firmware never moves the machine on its own.
- The web UI's Stop is not an emergency stop. While a firmware upload runs,
  it waits until the upload is done; the app's and the pendant's Stop do not.
- **Keep the full flash backup that `flash.py install` makes.** It is the only
  way back to stock, and it contains your serial number and Wi-Fi password:
  keep it private.

## Install

Step by step, with Wi-Fi setup and troubleshooting: **[docs/INSTALL.md](docs/INSTALL.md)**.

Short version: download `open-z1-<version>-z1.zip` from Releases and unzip it.
Then, in that folder:

1. `python -m pip install "esptool>=5"` (Python 3.10+)
2. Hold the BOOT button (on the Mainboard: the machine has to be opened) while
   switching the machine on, with the Z1 connected over USB.
3. `python flash.py install`. It backs up the full flash to
   `~/open-z1-backups`, then installs. Interrupted: run it again.
4. Switch the machine off and on again.

## Updates

Open the web UI (the machine's IP address in a browser) → **Maintenance**.

| Row | Updates | Sources |
|---|---|---|
| Mainboard | open-z1 | Stable or Beta releases of this repository |
| Motion controller | the controller that moves the machine | Makera or Carvera Community, Stable or Beta |

Press **Check**, then **Install**. The board downloads the release from GitHub
itself. A motion controller update restarts the motion controller, and the
machine homes; it is only possible while the machine is Idle.

**Upload file** installs a downloaded file instead: `open-z1-<version>-z1-ota.bin`
for the Mainboard (check it against `SHA256SUMS`), `lpc1768.bin`, Makera's
`MakeraZ1-<version>-bin.bin` or `firmware-z1-<version>.bin` for the motion
controller. Official open-z1 releases are signed; a board accepts a Mainboard
update only if it is signed with the key of the image it runs.

## Pendant (XHC WHB04B-6)

The pendant's USB dongle goes into the Z1's USB-C socket (with a USB-C to USB-A
OTG adapter). **The Z1's socket gives no 5 V by default:** the dongle needs a
powered OTG adapter, or the 2-pin jumper next to the board's 5 V regulator
closed (a header with a jumper cap; take it out before connecting a PC).

Switch it on in **Maintenance → Pendant → On**. While it is on, the USB socket
is the dongle's, so there is no USB console; a PC on the socket at power-on
skips pendant mode for that start.

| Keys | What they do |
|---|---|
| Axis knob X, Y, Z, A | the axis the wheel moves (B, C and OFF: none; on OFF the display freezes) |
| Step | step mode: each click moves the step knob's 0.001–1 mm at full speed (on 60 %, 100 % and Lead: nothing) |
| Continuous | continuous mode, the knob reads 2–100 %. Carvera Community firmware: the axis moves smoothly while the wheel turns, at that % of the top speed set in the Pendant row (300, 600 or 1000 mm/min), and stops about 0.25 s after the wheel stops or turns back. Makera's firmware: each click moves the % in hundredths of a mm (2 % = 0.02 mm, 100 % = 1 mm) |
| Start/Pause | pauses a running job or move (feed hold), and resumes it, also a job paused in the app (the machine then drives back to the cut and may restart the spindle) |
| Stop | halts the machine at once (then Alarm) |
| Reset | unlocks after an Alarm (the position may be off then: home if unsure) |
| Fn held | the rows show feed (mm/min), spindle (rpm) and feed override (%); the wheel does not move |
| Fn + Feed± / Spindle± | feed override 10–200 %, spindle override 50–200 %, in 10 % steps ("F:" / "S:" in the top line) |
| Fn + S-on/off | spindle on at its last speed, else 10000 rpm (Idle, a tool number set, not in laser mode) or off (no job running) |
| Fn + M-Home | homing (from Idle or Alarm, spindle still, no job) |

Continuous mode always moves a little however briefly the wheel turns: up to
about 0.4, 1.7 or 3.5 mm at the 300, 600 or 1000 mm/min top speed.

The wheel moves the machine only while it stands still and no job runs: not
while Fn is held, not during a tool change, not in a rotated work coordinate
system, and with the spindle on only from 10 s after it started. It waits
for each move and never queues more than 5 clicks. It never jogs past the
upper limit; the other limits are the motion controller's (homed axes only;
past them it goes to Alarm). Override and spindle keys are ignored during the
spindle's start and stop pauses and during homing.

Keep your hand near the machine's own stop: the pendant is not an emergency
stop. On the Community firmware even its Stop can be held back while a
command from the web UI or the app waits (during homing, probing or a dwell).

## Back to stock

Details: [docs/INSTALL.md](docs/INSTALL.md#going-back-to-stock).

1. Motion controller, only if you changed it: Maintenance → **Makera** →
   Check → Install.
2. Mainboard: hold BOOT while switching on, then `python flash.py restore`.
   It finds this machine's stock backup in `~/open-z1-backups` itself (or
   give the file).

## Building and contributing

`tools/build.sh` builds the firmware into `build/z1/` (ESP-IDF v6.1 in
podman, or directly where `idf.py` is on PATH; extra args go to `idf.py`).
Settings belong in `sdkconfig.defaults` or a Kconfig default: `menuconfig`
edits are lost.

CI builds unsigned. To test on your own Z1, sign the build with your own key
(`espsecure generate-signing-key --version 2 --scheme rsa3072 <key>` once;
espsecure comes with esptool), in place:
`espsecure sign-data --version 2 --keyfile <key> build/z1/z1fw-z1-l3.bin`,
and install it once with `python flash.py install`. From then on that board
accepts only images signed with your key. Releases are signed by the
maintainer.

Pull requests: one logical change per commit, saying why and how it was
tested; changes to motion, playback or the LPC link need a test on a real Z1.
Describe the stock firmware's behaviour only as observed; never copy,
translate or paraphrase its code or submit disassembly. Never commit keys,
flash dumps, captures, logs, MAC or IP addresses, SSIDs, passwords or serial
numbers.

## Licence

TBD — licence not decided yet. Until a licence is published, no rights to
use, copy or distribute this code are granted beyond those required by
law.

## Disclaimer

Not affiliated with Makera. Use at your own risk; installing it replaces the
manufacturer's firmware. "Makera" and "Z1" are trademarks of their owners.
