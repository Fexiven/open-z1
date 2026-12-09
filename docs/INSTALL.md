# Installing open-z1, and going back to stock

This replaces the firmware of the Z1's **Mainboard** (the ESP32-S3: Wi-Fi, app
connection, SD card, camera). The motion controller is not touched by the
install. It takes about 10 minutes, most of it the backup.

## What you need

- A computer (Windows, macOS or Linux) with **Python 3.10 or newer**
  (Windows: from python.org, with "Add python.exe to PATH" ticked).
- A **USB-C data cable** (some cables only charge: if the Z1 is not found, try
  another one).
- The release: `open-z1-<version>-z1.zip` from this repository's Releases
  page.

## 1. Prepare

1. Unzip the release into a folder.
2. Open a terminal in that folder (Windows: in Explorer, type `cmd` in the
   address bar and press Enter).
3. Install esptool:

   ```
   python -m pip install "esptool>=5"
   ```

   Use the same `python` here and later, so esptool lands where `flash.py`
   looks for it. On Windows it may be `py` instead of `python`, on macOS and
   Linux `python3`.

   If pip refuses with `externally-managed-environment` (recent Debian, Ubuntu,
   Homebrew), use a virtual environment in the release folder (Debian and
   Ubuntu first need `sudo apt install python3-venv`):

   ```
   python3 -m venv venv
   venv/bin/python -m pip install "esptool>=5"
   ```

   and then run `venv/bin/python flash.py ...` instead of `python flash.py ...`.

## 2. Put the Mainboard into download mode

1. Switch the machine **off**.
2. Connect the Z1's USB-C socket to the computer.
3. **Hold the BOOT button** and switch the machine **on**. Release BOOT after
   about 2 seconds.

The BOOT button sits on the Mainboard itself, so the machine has to be
opened to reach it. The machine does nothing visible in this mode; that is
normal. The next step tells you if it worked: `flash.py` either finds the Z1
or says `no Z1 found on USB`.

## 3. Install

```
python flash.py install
```

It first reads the **whole flash** into a backup file in `open-z1-backups` in
your home folder (`C:\Users\<you>\open-z1-backups` on Windows,
`/Users/<you>/open-z1-backups` on macOS, `/home/<you>/open-z1-backups` on
Linux), then installs.
The first backup it makes on a stock machine is printed as **your STOCK
backup**.

> **Copy the stock backup somewhere safe (USB stick, cloud folder you trust)
> before you do anything else.** It is the only way back to stock. It contains
> the machine's serial number and Wi-Fi password: do not share it.

Interrupted (cable pulled, power lost)? Put the board into download mode again
and run `python flash.py install` again. That is safe: your stock backup from
the first run is kept, and once open-z1's own settings exist they are not
overwritten again.

Then **switch the machine off and on again**.

## 4. Connect to Wi-Fi

If the Z1 was on Wi-Fi with the stock firmware, it joins the same network
again by itself: skip to step 5.

Otherwise the Z1 opens a setup hotspot, but only within the **first 10
minutes after power-on**: right away if no Wi-Fi is saved, after about 3
minutes if the saved network is not found.

- Network: `Makera_Z1_XXXX`
- Password: the machine's **serial number** (on its label)

Join it with a phone or laptop, open <http://192.168.4.1/>, pick your Wi-Fi
and enter its password. After 10 minutes the hotspot closes; switch the machine off
and on to get it back.

## 5. Check that it works

- The Makera app finds and connects to the machine as before.
- In a browser, open the machine's IP address (shown in the app, or in your
  router's device list, as `makera-z1-xxxx`). The open-z1 web UI appears.
  Its **Maintenance** tab shows the version and does all later updates; you
  do not need USB again.

## Troubleshooting

| Problem | What to do |
|---|---|
| `no Z1 found on USB` | Download mode (step 2) again; another cable; another USB port. Or give the port: `--port COM5` (Windows) / `--port /dev/ttyACM0` (Linux) / `--port /dev/cu.usbmodem…` (macOS). |
| Linux: `Permission denied` on the port | `sudo usermod -aG dialout $USER`, then log out and in. |
| `pip` not found | `python -m pip install "esptool>=5"`. |
| The hotspot does not appear | It only runs in the first 10 minutes after power-on, and only while no Wi-Fi is set up (or, after 3 minutes, while the saved one is out of reach). Switch off and on. |
| Something is wrong after installing | Go back to stock (below), and please open an issue. |

---

# Going back to stock

Do it in this order.

## 1. Motion controller (only if you changed it)

If you installed the **Carvera Community** firmware on the motion controller,
put Makera's firmware back first, while open-z1 still runs: web UI →
**Maintenance** → Motion controller → **Makera** → **Check** → **Install**.
The machine must be Idle. If you never changed the motion controller, skip
this.

## 2. Mainboard

1. Put the Mainboard into download mode (Install, step 2).
2. In the release folder:

   ```
   python flash.py restore
   ```

   It finds the stock backup of **this** machine in `open-z1-backups` by
   itself (it recognises the stock one; later backups are of open-z1) and
   writes it back. If the file is somewhere else, give it:

   ```
   python flash.py restore path/to/z1-backup-<mac>-<time>.bin
   ```

   It refuses a backup of another machine (that would give this one the other
   machine's serial number).
3. Switch the machine off and on again.

The machine is then exactly as it was when the backup was made: stock
firmware, and the stock settings (Wi-Fi, counters) from that day. Makera's
own updates work again as usual.

**No stock backup?** Then there is no way back to stock with this tool. Ask in
the issues; do not use another machine's backup.
