#!/usr/bin/env python3
"""The installer against a pretend flash chip: what it writes, and which badges it leaves alone."""
import pathlib, struct, sys, tempfile

ROOT = pathlib.Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools/mac"))
import keybox_install as k


def table(rows):
    out = b"".join(struct.pack("<HBBII16sI", 0x50AA, t, s, o, z, n.encode(), 0) for n, t, s, o, z in rows)
    return out.ljust(0x1000, b"\xff")


def chip(rows, top=b""):
    flash = bytearray(b"\x5a" * k.OTADATA + b"\xff" * (k.FLASH_SIZE - k.OTADATA))
    flash[k.TABLE:k.TABLE + 0x1000] = table(rows)
    flash[k.APP:k.APP + len(top)] = top
    return flash


class Pretend(k.Badge):
    flash = bytearray()

    def __init__(self, *_): pass
    def read(self, offset, size): return bytes(self.flash[offset:offset + size])
    def restart(self): pass

    def write(self, parts):
        for at, file in parts.items():
            data = file.read_bytes()
            self.flash[at:at + len(data)] = data


def refused(job):
    before = bytes(Pretend.flash)
    try:
        job()
    except SystemExit as said:
        assert bytes(Pretend.flash) == before, "it wrote although it refused"
        return str(said)
    raise AssertionError("it should have refused")


k.Badge = Pretend
with tempfile.TemporaryDirectory() as folder:
    home = pathlib.Path(folder)
    k.BACKUPS = home / "backup"
    build = home / "build"
    build.mkdir()
    (build / k.FILES[k.TABLE]).write_bytes(table(k.KEYBOX))
    (build / k.FILES[k.OTADATA]).write_bytes(b"\x01".ljust(0x2000, b"\xff"))
    (build / k.FILES[k.APP]).write_bytes((b"\xe9".ljust(0x20, b"\0") + b"\x32\x54\xcd\xab").ljust(0x50, b"\0") + b"passport_keybox".ljust(0x400, b"\0"))
    install = lambda: k.install("", "", str(build))

    Pretend.flash = chip([("nvs", 1, 2, 0x9000, 0x6000), ("phy_init", 1, 1, 0xF000, 0x1000), ("factory", 0, 0, 0x10000, 0x7F0000)])
    assert "not laid out" in refused(install)
    Pretend.flash = chip(k.STOCK, top=b"something")
    assert "in use" in refused(install)

    Pretend.flash = chip(k.STOCK)
    original = bytes(Pretend.flash)
    install()
    now = bytes(Pretend.flash)
    assert k.judge(now[k.TABLE:k.TABLE + 0x1000]) == "keybox" and now[k.APP] == 0xE9
    assert now[:k.TABLE] == original[:k.TABLE] and now[0x9000:k.OTADATA] == original[0x9000:k.OTADATA], "the original was touched"
    saved = list(k.BACKUPS.glob("original-*.bin"))
    assert len(saved) == 1 and saved[0].read_bytes() == original and saved[0].stat().st_mode & 0o77 == 0

    Pretend.flash[0x4FC000:0x4FC004] = b"keys"
    install()
    assert Pretend.flash[0x4FC000:0x4FC004] == b"keys" and len(list(k.BACKUPS.glob("*"))) == 1, "an update keeps the keys"
    Pretend.flash[k.OTADATA:k.OTADATA + 32] = b"\xff" * 32
    k.choose_keybox("", "")
    assert bytes(Pretend.flash[k.OTADATA:k.OTADATA + 4]) == b"\x01\0\0\0"

    k.uninstall("", "", False)
    assert Pretend.flash[0x4FC000:0x4FC004] == b"keys" and bytes(Pretend.flash[:k.OTADATA]) == original[:k.OTADATA]
    saved[0].unlink()
    install()
    k.uninstall("", "", True)
    assert k.is_blank(bytes(Pretend.flash[k.OTADATA:k.APP])), "the keys are gone"
    assert "Nothing was written" in refused(lambda: k.uninstall("", "", False))
print("ALL GOOD")
