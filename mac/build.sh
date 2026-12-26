#!/bin/bash
# Compiles the game program, one for all versions: bash program/build.sh   (from the folder that holds Play.command)
# Needs only Apple's Command Line Tools.  Goes on where it stopped if it was interrupted.
CODE=game
W=builds/$CODE/src
[ -d "$W/out" ] || { echo "STOPPED: builds/game is not there."; exit 1; }
APP="builds/$CODE/GA+ Recomp.app"
STAMP=$(cat program/*.c program/*.h program/*.m program/build.sh program/Info.plist program/code.txt | cksum)
[ "$(cat "builds/$CODE/done" 2>/dev/null)" = "$STAMP" ] && [ -f "$APP/Contents/MacOS/GA+ Recomp" ] && exit 0
if [ "$(cat "$W/stamp" 2>/dev/null)" != "$STAMP" ]; then
    rm -f "$W"/*.o "$W"/*.log
    # the translated code takes minutes: again only if something it is made with has changed
    LONG=$(cat program/ppc.h program/devices.h program/build.sh program/code.txt | cksum)
    [ "$(cat "$W/out/stamp" 2>/dev/null)" = "$LONG" ] || { rm -f "$W"/out/*.o "$W"/out/*.log; echo "$LONG" > "$W/out/stamp"; }
    cp program/*.c program/*.h program/*.m "$W/" || exit 1
    echo "$STAMP" > "$W/stamp"
fi
if [ "$(uname -sm)" = "Darwin arm64" ] && ! arch -x86_64 /usr/bin/true 2>/dev/null; then       # Apple silicon: the program is an Intel one
    echo "STOPPED: this Mac needs Rosetta for it. In Terminal:  softwareupdate --install-rosetta"; exit 1
fi
if [ "$(uname)" = Darwin ]; then
    export CC=clang
    export FLAGS="-arch x86_64 -mmacosx-version-min=11.3 -DPLAT -O2 -fbracket-depth=4096 -ffp-contract=off -fno-strict-aliasing -w -Wno-error=implicit-function-declaration -Wno-error=int-conversion -Wno-error=incompatible-function-pointer-types -I."
    # not AVX2: the compiler then uses "gather" loads, which are very slow on Intel processors with the fix for Downfall
    [ "$(uname -m)" = x86_64 ] && NATIVE="-march=native -mno-avx2"
    JOBS=$(sysctl -n hw.ncpu); WINDOW_FILE=plat_mac.m
else                                        # the test on Linux
    export CC=gcc FLAGS="-DPLAT -O1 -foptimize-sibling-calls -ffp-contract=off -fno-strict-aliasing -w -I."
    NATIVE=-march=native; JOBS=7; WINDOW_FILE=plat_test.c
fi
export NATIVE
cd "$W" || exit 1
cat > one.sh <<'END'
[ -f "$1.o" ] && { echo "  $1"; exit 0; }
extra=
case $1 in gpu.c) extra="-O3 $NATIVE -ffast-math";; out/*) extra="$NATIVE";; esac
case $1 in plat_mac.m) extra="-fobjc-arc -DRUMBLE";; esac
$CC $FLAGS $extra -c "$1" -o "$1.part" 2> "$1.log"
ok=$?
if [ $ok != 0 ] && [ "$1" = plat_mac.m ]; then      # an SDK without CoreHaptics: play without rumble
    $CC $FLAGS -fobjc-arc -c "$1" -o "$1.part" 2> "$1.again.log"
    ok=$?
fi
if [ $ok != 0 ]; then echo "  FAILED: $1"; head -30 "$1.log"; exit 255; fi
mv "$1.part" "$1.o"
echo "  $1"
END
OWN="gpu.c $WINDOW_FILE boot.c hle.c runtime.c audio.c gx.c input.c prof.c exi.c realdraw.c plat_posix.c"
echo "Compiling (once for all games and voices; about 30 parts, several minutes)..."
START=$(date +%s)
# the short parts first, so that a problem shows at once
echo $OWN | tr ' ' '\n' | xargs -n 1 -P $JOBS sh one.sh || { echo "STOPPED: compiling failed"; exit 1; }
ls out/*.c | xargs -n 1 -P $JOBS sh one.sh || { echo "STOPPED: compiling failed"; exit 1; }
OBJ=
for f in $OWN out/*.c; do OBJ="$OBJ $f.o"; done
if [ "$(uname)" = Darwin ]; then
    $CC -arch x86_64 -mmacosx-version-min=11.3 $OBJ -o game -framework Cocoa -framework OpenGL -framework AudioToolbox \
        -framework GameController -framework CoreHaptics 2> link.log \
    || $CC -arch x86_64 -mmacosx-version-min=11.3 $OBJ -o game -framework Cocoa -framework OpenGL -framework AudioToolbox -framework GameController 2>> link.log
else
    $CC $OBJ -o game /usr/lib/x86_64-linux-gnu/libX11.so.6 /usr/lib/x86_64-linux-gnu/libGL.so.1 -lpthread -lm -rdynamic 2> link.log
fi || { echo "STOPPED: linking failed"; head -30 link.log; exit 1; }
cd ../../.. || exit 1
rm -rf "$APP"
mkdir -p "$APP/Contents/MacOS" "$APP/Contents/Resources"
mv "$W/game" "$APP/Contents/MacOS/GA+ Recomp" && chmod +x "$APP/Contents/MacOS/GA+ Recomp"
cp program/Info.plist "$APP/Contents/"
cp program/GA_Game.icns "$APP/Contents/Resources/"
[ "$(uname)" = Darwin ] && codesign --force -s - "$APP" 2>/dev/null
echo "$STAMP" > "builds/$CODE/done"
rm -f "$W"/*.o
echo "Done in $(( $(date +%s) - START )) seconds."
