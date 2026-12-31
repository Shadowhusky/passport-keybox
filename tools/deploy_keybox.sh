#!/bin/bash
# Installs the last build. Never use `idf.py flash`: it writes over the original firmware.
set -euo pipefail
cd "$(dirname "$0")/.."

python3 tools/gen_ota0_selector.py dist/keybox_ota0_otadata.bin
cp -f build/partition_table/partition-table.bin build/passport_keybox.bin dist/
exec .venv/bin/python tools/mac/keybox_cli.py install dist
