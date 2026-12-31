#!/bin/bash
# Builds docs/explainer/badge.js: the badge UI as WebAssembly for the explainer page. Needs Docker.
set -euo pipefail
cd "$(dirname "$0")/../.."
mkdir -p build-host/web docs/explainer
docker run --rm -v "$PWD":/src -w /src emscripten/emsdk:4.0.15 bash -c '
  set -e
  LV=managed_components/lvgl__lvgl
  F="-O2 -w -DLV_CONF_INCLUDE_SIMPLE -Itools/sim/stubs -I$LV -I$LV/src -Imain -Imain/ui -Imain/core -Imain/services -Icomponents/bsp/include"
  export F LV
  { find $LV/src main/ui -name "*.c" ! -name ui_kit.c ! -name assistant.c; ls main/core/{totp,hid_defs,crypto_hash,rec_fmt,spectrum,ssh_ask,wake_time,batt_log,sonar}.c tools/sim/web.c; } > build-host/web/sources.txt
  # LVGL stays compiled; ours is quick and its headers change.
  xargs -P 8 -I{} bash -c "o=build-host/web/\$(echo {} | tr / _).o; case {} in \$LV/*) [ \$o -nt {} ] && exit 0;; esac; emcc \$F -c {} -o \$o" < build-host/web/sources.txt
  sed "s|/|_|g; s|^|build-host/web/|; s|\$|.o|" build-host/web/sources.txt > build-host/web/objs.txt
  emcc -O2 @build-host/web/objs.txt -o docs/explainer/badge.js -sSINGLE_FILE=1 -sMODULARIZE=1 -sEXPORT_NAME=makeBadge -sENVIRONMENT=web,node \
    -sALLOW_MEMORY_GROWTH=1 -sSTACK_SIZE=1MB -sEXPORTED_RUNTIME_METHODS=HEAPU8,ccall'
ls -la docs/explainer
