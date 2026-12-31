#!/usr/bin/env python3
"""Puts the firmware in dist into build-host/keybox-firmware.zip, the file that `keybox install` downloads from a release.

  python3 tools/pack_release.py && gh release create vX.Y.Z build-host/keybox-firmware.zip
"""
import hashlib, json, pathlib, zipfile

ROOT = pathlib.Path(__file__).resolve().parent.parent
FILES = ("partition-table.bin", "keybox_ota0_otadata.bin", "passport_keybox.bin")

target = ROOT / "build-host/keybox-firmware.zip"
sums = {}
with zipfile.ZipFile(target, "w", zipfile.ZIP_DEFLATED) as pack:
    for name in FILES:
        data = (ROOT / "dist" / name).read_bytes()
        sums[name] = hashlib.sha256(data).hexdigest()
        pack.writestr(name, data)
    pack.writestr("sha256.json", json.dumps(sums, indent=2))
print(target, target.stat().st_size // 1024, "KB")
