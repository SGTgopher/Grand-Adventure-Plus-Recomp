#!/bin/bash
# Compiles the game if need be and starts it with the choices in settings.txt.  For the launcher and Play.command.
cd "$(dirname "$0")/.." || exit 1
. program/games.sh                         # STOCK, JP, EN: the game codes, V..: their numbers in the program; TWO, ACE: the version numbers
. program/settings.sh
load_settings
if [ "$GAME" = stock ]; then CODE=$STOCK NUMBER=$VSTOCK; DISC=stock_ga
else
    if [ "$VOICE" = jp ]; then CODE=$JP NUMBER=$VJP; else CODE=$EN NUMBER=$VEN; fi
    [ "$INTRO" = none ] && DISC=${GAME}_${VOICE}_ga || DISC=${GAME}_${VOICE}_$INTRO
fi
[ -f "installed/discs/$DISC.disc" ] || { echo "STOPPED: This version is not installed: installed/discs/$DISC.disc is missing." | tee last_build.txt; exit 1; }
bash program/build.sh 2>&1 | tee last_build.txt
[ -f builds/game/done ] && ! grep -q "^STOPPED" last_build.txt || { echo; echo "It could not be built: please send last_build.txt."; exit 1; }
# the save file in use; "stock" or "plus": the save on it is given the game code this build looks for, as the Windows launcher does
MEMCARD=$(python3 -I -X utf8 program/launcher/cards.py prepare "$([ "$GAME" = stock ] && echo stock || echo plus)" 2>&1) || { echo "$MEMCARD" | tail -1 | tee last_build.txt; exit 1; }
export PLAY=1 AUTOLOAD=1 LOGOS=0 FPS=60 MEMCARD SCALE=$RES AA HELPLINE=installed/helpline.bin SHADERS=shaders.bin VOLUME
export VARIANT=$NUMBER LOOK=$((TEXT - 1)) CARD_BLEND=$CARD CARD_GEOMETRY=$CARD
unset OUT WINDOW COUNTER AUDIO
case $SCREEN in                            # full screen: WINDOW is what the menu goes back to
1|3) export WINDOW=$((SIZE * 16 / 9))x$SIZE WIDE=1;; *) export WINDOW=$((SIZE * 4 / 3))x$SIZE WIDE=0;;
esac
case $SCREEN in 3|4) export OUT=screen;; esac
case $COUNT in 2) export COUNTER=2;; 3) export COUNTER=1;; 4) export COUNTER=3;; 5) export COUNTER=4;; esac
[ "$SOUND" = 1 ] && export AUDIO=1
# always given, so that the game's own menu can change the textures while playing; LOOK says what is shown
export RECOLOUR=textures/anime_colors.bin TEXTURES=sharp_textures RECOLOUR_STOCK=0
[ "$GAME" = stock ] && export RECOLOUR_STOCK=1 TEXTURES=sharp_textures,sharp_textures/stock_only
mkdir -p frames screenshots
[ -f saves/before_first_mac_game.raw ] || cp "$MEMCARD" saves/before_first_mac_game.raw
echo "Starting. Options (Start) skips the opening movie; Esc or Cmd+Q ends the game."
{ echo "save file $MEMCARD"; echo "game $DISC $CODE/$NUMBER intro $INTRO screen $SCREEN size $SIZE res $RES aa $AA textures $TEXT card $CARD"; date; } > last_game.txt
env INTRO=$([ "$INTRO" = none ] && echo 0 || echo 1) "builds/game/GA+ Recomp.app/Contents/MacOS/GA+ Recomp" "builds/game/dol/$CODE.dol" "installed/discs/$DISC.disc" </dev/null 2>&1 | tee -a last_game.txt | grep --line-buffered -E '^\[mac\]|^\[host\] (window|frame|models)|^STOPPED|error'
END=${PIPESTATUS[0]}
echo "game program ended with $END" | tee -a last_game.txt
# what was changed in the game's menu bar stays:  [set] scale wide w h full aa fps show counter look volume native
SET=$(grep '^\[set\] ' last_game.txt | tail -1)
if [ -n "$SET" ]; then
    set -- ${SET#\[set\] }
    if [ $# -ge 11 ]; then
        RES=$1 AA=$6 TEXT=$((${10} + 1)) VOLUME=${11}
        if [ "$5" = 1 ]; then [ "$2" = 1 ] && SCREEN=3 || SCREEN=4; else [ "$2" = 1 ] && SCREEN=1 || SCREEN=2; SIZE=$4; fi
        case $9 in 0) COUNT=1;; 1) COUNT=3;; 2) COUNT=2;; 3) COUNT=4;; 4) COUNT=5;; esac
        save_settings
    fi
fi
exit "$END"
