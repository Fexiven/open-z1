#!/usr/bin/env python3
"""Install open-z1 on a Makera Z1, or put a backup back.

    python flash.py install [--port PORT]
    python flash.py restore [BACKUP.bin] [--port PORT] [--force]

First hold BOOT while switching the Z1 on (USB connected).
restore without a file puts back this machine's stock backup.
Needs esptool 5: pip install "esptool>=5"
"""

import argparse
import struct
import sys
import time
from pathlib import Path

from esptool import cmds
from esptool.util import FatalError
from serial.tools import list_ports

HERE = Path(__file__).resolve().parent
BACKUPS = Path.home() / "open-z1-backups"
OLD_BACKUPS = Path.home() / "openz1-backups"  # before 1.1.0
FLASH_SIZE = 16 << 20

# Stock: partition table at 0x8000, settings (NVS) at 0x9000, 16 KB.
# open-z1 keeps its table at 0x10000 and the settings at 0x11000.
STOCK_TABLE = 0x8000
STOCK_NVS, STOCK_NVS_SIZE = 0x9000, 0x4000
NVS = 0x11000


def fail(msg):
    sys.exit(f"error: {msg}")


def connect(port):
    if not port:
        ports = [p.device for p in list_ports.comports() if p.vid == 0x303A]
        if not ports:
            fail("no Z1 found on USB. Hold BOOT while switching the machine on, "
                 "check the cable (it must carry data), or give --port.")
        if len(ports) > 1:
            fail(f"more than one Espressif device on USB ({', '.join(ports)}): unplug the others, "
                 "or give --port.")
        port = ports[0]
    try:
        esp = cmds.detect_chip(port, connect_mode="no-reset")
        esp = cmds.run_stub(esp)
        cmds.attach_flash(esp)
        size = cmds.detect_flash_size(esp)
    except (FatalError, OSError) as e:
        fail(f"no answer from {port} ({e}). Is the Z1 in download mode (hold BOOT while switching on)? "
             "Nothing was written.")
    if esp.CHIP_NAME != "ESP32-S3" or size != "16MB":
        fail(f"{port} is an {esp.CHIP_NAME} with {size} flash, not a Z1 Mainboard "
             "(ESP32-S3, 16MB). Nothing was written.")
    return esp


def board_mac(esp):
    return "".join(f"{b:02x}" for b in esp.read_mac())


def write(esp, offset, data):
    cmds.write_flash(esp, [(offset, data)])


def stock_nvs(flash):
    """The settings partition (offset, size) in stock's table at 0x8000, or None."""
    for i in range(STOCK_TABLE, STOCK_TABLE + 0xC00, 32):
        magic, ptype, subtype, offset, size = struct.unpack_from("<HBBII", flash, i)
        if magic != 0x50AA:  # end of the table (0xEBEB: its MD5 entry, 0xFFFF: empty)
            break
        if ptype == 1 and subtype == 2:  # data, nvs
            return offset, size
    return None


def has_table(flash, offset):
    return flash[offset:offset + 2] == b"\xaa\x50"


def is_stock(flash):
    """Stock's table at 0x8000, and not yet open-z1's at 0x10000. install writes
    open-z1's table first, so until then stock's partitions are untouched (the
    settings copy at 0x11000 lies in stock's unused gap before 0x20000)."""
    return has_table(flash, STOCK_TABLE) and not has_table(flash, 0x10000)


def firmware():
    """offset -> bytes, from flash_args next to this script (or build/z1)."""
    folder = HERE if (HERE / "flash_args").is_file() else HERE / "build" / "z1"
    if not (folder / "flash_args").is_file():
        fail(f"no flash_args next to {Path(__file__).name}: run it from the unzipped release folder.")
    images = {}
    for line in (folder / "flash_args").read_text().splitlines()[1:]:
        offset, name = line.split()
        path = folder / name
        if not path.is_file():
            path = folder / Path(name).name
        images[int(offset, 0)] = path.read_bytes()
    return images


def install(port):
    images = firmware()
    esp = connect(port)

    # 1. Back up the whole flash.
    print("Backing up the full flash (a few minutes) ...")
    flash = cmds.read_flash(esp, 0, FLASH_SIZE)
    BACKUPS.mkdir(exist_ok=True)
    mac = board_mac(esp)
    backup = BACKUPS / f"z1-backup-{mac}-{time.strftime('%Y%m%d-%H%M%S')}.bin"
    backup.write_bytes(flash)
    print(f"Backup: {backup}")
    print("  It contains the serial number and Wi-Fi password: keep it private.")
    if is_stock(flash):
        print("  This is your STOCK backup: it is the only way back to stock. Keep a copy.")

    # 2. On stock, copy the settings (serial number, Wi-Fi, counters) to where
    #    open-z1 keeps them. If open-z1's table is already there, an earlier
    #    run got past this step: the copy is done, and open-z1 may since have
    #    changed the settings, so they are left alone (as on open-z1).
    if has_table(flash, STOCK_TABLE):
        if stock_nvs(flash) != (STOCK_NVS, STOCK_NVS_SIZE):
            fail(f"stock firmware with an unknown flash layout {stock_nvs(flash)}; nothing was written. "
                 "Please report this (without the backup file).")
        if is_stock(flash):
            print(f"Stock firmware found: copying the settings to {NVS:#x}")
            write(esp, NVS, flash[STOCK_NVS:STOCK_NVS + STOCK_NVS_SIZE] + b"\xff" * 0x2000)
        else:
            print("Finishing an interrupted install (the settings were copied then).")

    # 3. Firmware: partition table, otadata, app, then the bootloader.
    for offset in (0x10000, 0x17000, 0x20000, 0x0):
        write(esp, offset, images[offset])

    # 4. Remove stock's old partition table and settings.
    write(esp, STOCK_TABLE, b"\xff" * 0x8000)

    cmds.reset_chip(esp, "hard-reset")
    print("Done. Switch the machine off and on again.")


def find_stock_backup(mac):
    """This board's stock backup: the oldest one with a stock partition table."""
    files = sorted((f for d in (BACKUPS, OLD_BACKUPS) if d.is_dir()
                    for f in d.glob(f"z1-backup-{mac}-*.bin")),
                   key=lambda f: f.name)  # the name ends with the date
    for f in files:
        with f.open("rb") as fh:
            if is_stock(fh.read(0x10002)):
                return f
    fail(f"no stock backup for this machine (MAC {mac}) in {BACKUPS}. Give the file.")


def restore(port, backup, force):
    esp = connect(port)
    mac = board_mac(esp)
    path = Path(backup) if backup else find_stock_backup(mac)
    if not path.is_file():
        fail(f"{path}: no such file.")
    data = path.read_bytes()
    if len(data) != FLASH_SIZE:
        fail(f"{path} is {len(data)} bytes, not a full 16 MB backup.")
    if mac not in path.name and not force:
        fail(f"{path.name} is not from this machine (MAC {mac}); it would give it another "
             "machine's serial number. --force writes it anyway.")
    print(f"Restoring {path} ({'stock' if is_stock(data) else 'open-z1'}, a few minutes) ...")
    write(esp, 0, data)
    cmds.reset_chip(esp, "hard-reset")
    print("Restored. Switch the machine off and on again.")


def main():
    p = argparse.ArgumentParser(description="Install open-z1, or restore a full flash backup.")
    p.add_argument("command", choices=["install", "restore"])
    p.add_argument("backup", nargs="?", help="backup file (restore only; default: this machine's stock backup)")
    p.add_argument("--port", help="serial port (default: the Espressif USB device)")
    p.add_argument("--force", action="store_true", help="restore a backup of another machine")
    args = p.parse_args()
    if args.command == "install":
        if args.backup:
            p.error("install takes no file")
        install(args.port)
    else:
        restore(args.port, args.backup, args.force)


if __name__ == "__main__":
    main()
