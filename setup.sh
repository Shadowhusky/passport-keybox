#!/bin/bash
# Prepares this Mac: Python packages in .venv, the Swift helpers, and the `keybox` command in ~/.local/bin. Then `keybox setup` asks for the rest.
set -euo pipefail
cd "$(dirname "$0")"
say_yes() { [ -t 0 ] && read -r -p "$1 [Y/n] " answer && [[ ! "$answer" =~ ^[Nn] ]]; }

[ "$(uname -s)" = Darwin ] || { echo "The keybox command and the hub need a Mac."; exit 1; }
[ "$(uname -m)" = arm64 ] || { echo "Only Macs with Apple silicon are supported."; exit 1; }
if ! xcrun --find swiftc >/dev/null 2>&1; then
    echo "Apple's command line tools are missing. macOS opens a window to install them."
    xcode-select --install 2>/dev/null || true
    echo "When that is done, run ./setup.sh again."
    exit 1
fi
find_python() { command -v python3.14 || command -v python3.13 || command -v python3.12 || command -v python3.11 || command -v python3; }
is_new_enough() { "$1" -c 'import sys; sys.exit(sys.version_info < (3, 11))' 2>/dev/null; }
python=$(find_python || true)
if [ ! -x .venv/bin/python ] && ! is_new_enough "$python"; then
    command -v brew >/dev/null && say_yes "Python 3.11 or newer is needed. Install it with Homebrew?" && brew install python && python=$(find_python)
    is_new_enough "$python" || { echo "Python 3.11 or newer is needed: brew install python, or python.org"; exit 1; }
fi

echo "Getting ready. This takes a minute or two..."
[ -x .venv/bin/python ] || "$python" -m venv .venv
.venv/bin/pip install --quiet --disable-pip-version-check -r requirements.txt
./tools/build_mac.sh

mkdir -p ~/.local/bin
printf '#!/bin/sh\nexec "%s/.venv/bin/python" "%s/tools/mac/keybox_cli.py" "$@"\n' "$PWD" "$PWD" > ~/.local/bin/keybox
chmod +x ~/.local/bin/keybox
line='export PATH="$HOME/.local/bin:$PATH"'
case ":$PATH:" in *":$HOME/.local/bin:"*) ;; *)
    if say_yes "Add ~/.local/bin to your PATH in ~/.zshrc, so that new windows know the keybox command?"; then
        printf '\n%s\n' "$line" >> ~/.zshrc
    else
        echo "Your PATH misses ~/.local/bin. Add this to ~/.zshrc: $line"
    fi ;;
esac
echo
if [ -t 0 ]; then exec ~/.local/bin/keybox setup; fi
echo "Ready. Plug the badge in and run: keybox setup"
