#!/bin/bash
# Prepares this Mac: Python packages in .venv, the Swift helpers, and the `keybox` command in ~/.local/bin.
set -euo pipefail
cd "$(dirname "$0")"
[ "$(uname -s)" = Darwin ] || { echo "The keybox command and the hub need a Mac."; exit 1; }
[ "$(uname -m)" = arm64 ] || { echo "Only Macs with Apple silicon are supported."; exit 1; }
xcrun --find swiftc >/dev/null 2>&1 || { echo "First install Apple's command line tools: xcode-select --install"; exit 1; }
python=$(command -v python3.14 || command -v python3.13 || command -v python3.12 || command -v python3.11 || command -v python3)
"$python" -c 'import sys; sys.exit(sys.version_info < (3, 11))' || { echo "Python 3.11 or newer is needed: brew install python"; exit 1; }

[ -x .venv/bin/python ] || "$python" -m venv .venv
.venv/bin/pip install --quiet --disable-pip-version-check -r requirements.txt
./tools/build_mac.sh

mkdir -p ~/.local/bin
printf '#!/bin/sh\nexec "%s/.venv/bin/python" "%s/tools/mac/keybox_cli.py" "$@"\n' "$PWD" "$PWD" > ~/.local/bin/keybox
chmod +x ~/.local/bin/keybox
echo
echo "Ready. Plug the badge in and run: keybox install"
case ":$PATH:" in *":$HOME/.local/bin:"*) ;; *) echo "Your PATH misses ~/.local/bin. Add it: echo 'export PATH=\"\$HOME/.local/bin:\$PATH\"' >> ~/.zshrc, then open a new window." ;; esac
