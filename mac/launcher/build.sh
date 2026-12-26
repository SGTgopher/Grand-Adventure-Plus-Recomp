#!/bin/bash
# Makes "GA+ Recomp.app", the launcher, next to Play.command.  A few seconds; nothing to do if it is up to date.
cd "$(dirname "$0")/../.." || exit 1
APP="GA+ Recomp.app"
STAMP=$(cat program/launcher/* program/GA_Game.icns | cksum)
[ "$(cat "$APP/Contents/Resources/stamp" 2>/dev/null)" = "$STAMP" ] && [ -x "$APP/Contents/MacOS/GA+ Recomp" ] && exit 0
NEW=$(mktemp -d) || exit 1
trap 'rm -rf "$NEW"' EXIT
mkdir -p "$NEW/a.app/Contents/MacOS" "$NEW/a.app/Contents/Resources"
clang -arch x86_64 -mmacosx-version-min=11.3 -O2 -fobjc-arc $LAUNCHER_FLAGS program/launcher/launcher.m -o "$NEW/a.app/Contents/MacOS/GA+ Recomp" \
    -framework Cocoa -framework GameController || { echo "STOPPED: the launcher could not be compiled"; exit 1; }
cp program/launcher/Info.plist "$NEW/a.app/Contents/"
cp program/GA_Game.icns "$NEW/a.app/Contents/Resources/"
echo "$STAMP" > "$NEW/a.app/Contents/Resources/stamp"
codesign --force -s - "$NEW/a.app" 2>/dev/null
rm -rf "$APP"
mv "$NEW/a.app" "$APP"
