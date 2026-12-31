#!/bin/bash
# Compiles the Swift helpers of the hub.
set -euo pipefail
cd "$(dirname "$0")/mac"
build() { swiftc -O -target "arm64-apple-macosx$1" "${@:3}" "$2.swift" -o "$(echo "$2" | tr '[:upper:]' '[:lower:]')"; }
build 14.0 KeyBoxHids &
build 14.0 KeyBoxEye -swift-version 5 &
build 14.0 KeyBoxQR &
wait
# The assistant hears with the recogniser of macOS 26. Without it whisper-cpp does the work.
build 26.0 KeyBoxHear -parse-as-library 2>/dev/null || echo "Skipped KeyBoxHear: it needs macOS 26 and its tools."
