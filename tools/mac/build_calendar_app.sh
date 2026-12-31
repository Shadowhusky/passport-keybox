#!/bin/sh
# Builds "KeyBox Calendar.app" into ~/.config/keybox (or the folder given). It does not start it.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
folder=${1:-"$HOME/.config/keybox"}
app="$folder/KeyBox Calendar.app"

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
new="$work/KeyBox Calendar.app"
mkdir -p "$folder" "$new/Contents/MacOS"
swiftc -O -target arm64-apple-macosx14.0 "$here/KeyBoxCalendar.swift" -o "$new/Contents/MacOS/KeyBoxCalendar"
cat > "$new/Contents/Info.plist" <<'PLIST'
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
    <key>CFBundleIdentifier</key><string>uk.keybox.calendar</string>
    <key>CFBundleName</key><string>KeyBox Calendar</string>
    <key>CFBundleExecutable</key><string>KeyBoxCalendar</string>
    <key>CFBundlePackageType</key><string>APPL</string>
    <key>CFBundleShortVersionString</key><string>1.0</string>
    <key>CFBundleVersion</key><string>1</string>
    <key>LSMinimumSystemVersion</key><string>14.0</string>
    <key>LSUIElement</key><true/>
    <key>NSCalendarsFullAccessUsageDescription</key><string>KeyBox shows your next events on the badge.</string>
</dict>
</plist>
PLIST
plutil -lint -s "$new/Contents/Info.plist"
codesign --force --sign - --identifier uk.keybox.calendar "$new"
rm -rf "$app"
mv "$new" "$app"
echo "$app"
