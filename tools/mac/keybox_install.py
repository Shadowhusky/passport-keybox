"""Puts KeyBox on a badge next to its original firmware, and takes it off again.

It writes only above 0x4FA000, where the TRAE edition has nothing, and the partition table. A badge that is laid out
in any other way is left alone. Before the first install the whole flash is copied to ~/KeyBox Backup.
"""
from __future__ import annotations
import binascii
import hashlib
import json
import os
import struct
import subprocess
import tempfile
import time
import urllib.request
import zipfile
from pathlib import Path

BACKUPS = Path.home() / "KeyBox Backup"
RELEASE = "https://github.com/Shadowhusky/passport-keybox/releases/latest/download/keybox-firmware.zip"
TABLE, OTADATA, APP = 0x8000, 0x4FA000, 0x510000
FLASH_SIZE, APP_ROOM = 0x800000, 0x2F0000
FILES = {TABLE: "partition-table.bin", OTADATA: "keybox_ota0_otadata.bin", APP: "passport_keybox.bin"}
STOCK = [("nvs", 1, 2, 0x9000, 0x6000), ("phy_init", 1, 1, 0xF000, 0x1000), ("factory", 0, 0, 0x10000, 0x300000), ("imgstore", 1, 0x82, 0x310000, 0x20000),
         ("imgframe", 1, 0x82, 0x330000, 0x26000), ("cardid", 1, 2, 0x356000, 0x4000), ("imguser", 1, 0x82, 0x35A000, 0x20000),
         ("audio", 1, 0x82, 0x37A000, 0x80000), ("imgava", 1, 0x82, 0x3FA000, 0x100000)]
KEYBOX = STOCK + [("otadata", 1, 0, OTADATA, 0x2000), ("keyvault", 1, 2, 0x4FC000, 0xE000), ("ota_0", 0, 0x10, APP, APP_ROOM)]


def rows(table: bytes) -> list[tuple]:
    found = []
    for at in range(0, len(table) - 31, 32):
        magic, kind, sub, offset, size, name = struct.unpack("<HBBII16s", table[at:at + 28])
        if magic != 0x50AA:
            break
        found.append((name.rstrip(b"\0").decode("utf-8", "replace"), kind, sub, offset, size))
    return found


def judge(table: bytes) -> str:
    """'keybox', 'stock', or the reason why this badge is left alone."""
    found = rows(table)
    if found == KEYBOX:
        return "keybox"
    if found == STOCK:
        return "stock"
    return "Its flash is not laid out like the TRAE edition of the AI Passport:\n" + "\n".join(f"  {n:10} {o:#08x} {s:#08x}" for n, _, _, o, s in found)


def is_blank(data: bytes) -> bool:
    return data.count(0xFF) == len(data)


def is_keybox_app(data: bytes) -> bool:
    """By the description that ESP-IDF puts behind the first header: magic number, then the project name."""
    return data[:1] == b"\xe9" and data[0x20:0x24] == b"\x32\x54\xcd\xab" and data[0x50:0x70].rstrip(b"\0") == b"passport_keybox"


class Badge:
    def __init__(self, esptool: str, port: str) -> None:
        self.start = [esptool, "--port", port, "--baud", "921600", "--before", "usb-reset"]

    def _run(self, *what: str, is_last: bool = False) -> None:
        quiet = subprocess.run([*self.start, "--after", "hard-reset" if is_last else "no-reset", *what], capture_output=True, text=True)
        if quiet.returncode:
            raise SystemExit("esptool stopped:\n" + "\n".join((quiet.stdout + quiet.stderr).strip().splitlines()[-6:]))

    def read(self, offset: int, size: int) -> bytes:
        with tempfile.TemporaryDirectory() as folder:
            file = Path(folder) / "part.bin"
            self._run("read-flash", hex(offset), hex(size), str(file))
            return file.read_bytes()

    def write(self, parts: dict[int, Path]) -> None:
        self._run("write-flash", *(word for at in sorted(parts) for word in (hex(at), str(parts[at]))), is_last=True)

    def restart(self) -> None:
        self._run("flash-id", is_last=True)


def firmware(folder: str | None) -> dict[int, Path]:
    """What to install: a folder with a build, or the latest release."""
    home = Path(folder or tempfile.mkdtemp(prefix="keybox-")).expanduser()
    if not folder:
        print("Downloading the latest release...")
        urllib.request.urlretrieve(RELEASE, home / "firmware.zip")
        with zipfile.ZipFile(home / "firmware.zip") as pack:
            sums = json.loads(pack.read("sha256.json"))
            for name in FILES.values():
                data = pack.read(name)
                if hashlib.sha256(data).hexdigest() != sums[name]:
                    raise SystemExit(f"{name} was damaged on the way. Try again.")
                (home / name).write_bytes(data)
    parts = {at: home / name for at, name in FILES.items()}
    for part in parts.values():
        if not part.exists():
            raise SystemExit(f"Missing: {part}")
    if parts[APP].stat().st_size > APP_ROOM or not is_keybox_app(parts[APP].read_bytes()) or rows(parts[TABLE].read_bytes()) != KEYBOX:
        raise SystemExit("These files are not a KeyBox firmware.")
    return parts


def save(name: str, data: bytes) -> Path:
    BACKUPS.mkdir(mode=0o700, exist_ok=True)
    file = BACKUPS / name
    with os.fdopen(os.open(file, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600), "wb") as out:
        out.write(data)
    return file


def install(esptool: str, port: str, folder: str | None = None) -> None:
    parts, badge = firmware(folder), Badge(esptool, port)
    state = judge(badge.read(TABLE, 0x1000))
    if state not in ("stock", "keybox"):
        badge.restart()
        raise SystemExit(f"Nothing was written. {state}")
    if state == "stock":
        print("Copying the whole flash of the badge first. This takes about a minute...")
        flash = badge.read(0, FLASH_SIZE)
        if judge(flash[TABLE:TABLE + 0x1000]) != "stock" or not (is_blank(flash[OTADATA:]) or is_keybox_app(flash[APP:APP + 0x100])):
            badge.restart()
            raise SystemExit("Nothing was written. The upper part of the flash is in use, and KeyBox would overwrite it.")
        print(f"Saved {save(time.strftime('original-%Y%m%d-%H%M%S.bin'), flash)}. Keep it: it is your way back, and it holds the identity of your badge.")
    print("Installing KeyBox...")
    badge.write(parts)
    print("Done. The badge starts KeyBox by itself. Back to the original firmware: Settings, Original firmware, or keybox stock --yes")


def choose_keybox(esptool: str, port: str) -> None:
    """Back from the original firmware."""
    badge = Badge(esptool, port)
    if judge(badge.read(TABLE, 0x1000)) != "keybox":
        badge.restart()
        raise SystemExit("KeyBox is not on this badge. Run: keybox install")
    entry = struct.pack("<I", 1) + b"\xff" * 24 + struct.pack("<I", binascii.crc32(struct.pack("<I", 1), 0xFFFFFFFF))
    with tempfile.TemporaryDirectory() as folder:
        part = Path(folder) / "otadata.bin"
        part.write_bytes(entry.ljust(0x2000, b"\xff"))
        badge.write({OTADATA: part})


def uninstall(esptool: str, port: str, is_clearing: bool) -> None:
    """The original partition table comes back, so the original firmware starts. Its own data was never touched."""
    saved = sorted(BACKUPS.glob("original-*.bin")) if BACKUPS.exists() else []
    if not saved:
        raise SystemExit(f"There is no copy of the original in {BACKUPS}. The badge can still switch: keybox stock --yes")
    page = saved[-1].read_bytes()[TABLE:TABLE + 0x1000]
    badge = Badge(esptool, port)
    if judge(page) != "stock" or judge(badge.read(TABLE, 0x1000)) != "keybox":
        badge.restart()
        raise SystemExit("Nothing was written. This is not a badge with KeyBox, or the copy is not of an original badge.")
    with tempfile.TemporaryDirectory() as folder:
        part = Path(folder) / "table.bin"
        part.write_bytes(page)
        parts = {TABLE: part}
        if is_clearing:
            blank = Path(folder) / "blank.bin"
            blank.write_bytes(b"\xff" * (APP - OTADATA))
            parts[OTADATA] = blank
        badge.write(parts)
    print("The original firmware starts again. " + ("Your KeyBox keys are erased." if is_clearing else
          "Your KeyBox keys are still on the badge, for when you install it again. Before you give the badge away: keybox uninstall --clear"))
