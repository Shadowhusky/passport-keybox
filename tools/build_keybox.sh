#!/bin/bash
# Tests the plain C parts, then builds the firmware in Docker. The result is in dist.
set -euo pipefail
cd "$(dirname "$0")/.."
mkdir -p build-host dist
clang -std=c11 -O2 -g -Wall -Wextra -I main/core tests/host_test.c main/core/kb_input.c main/core/hid_defs.c main/core/totp.c main/core/rec_fmt.c main/core/crypto_hash.c main/core/ssh_ask.c main/core/wake_time.c main/core/batt_log.c main/core/sense.c main/core/sonar.c -o build-host/host_tests
./build-host/host_tests
docker run --rm -u 0 -v "$PWD:/project" -w /project espressif/idf:v5.5.3 idf.py build
python3 tools/gen_ota0_selector.py dist/keybox_ota0_otadata.bin
cp -f build/partition_table/partition-table.bin build/passport_keybox.bin dist/
ls -lh dist
