#!/bin/bash
# GA+ Recomp for Mac.  Double-click, or in Terminal:  bash "Play.command"
# Makes and opens the launcher, "GA+ Recomp.app"; from then on that can be opened by itself.  With  --text  the menu is here in Terminal.
cd "$(dirname "$0")" || exit 1
clear 2>/dev/null
if [ "$(uname)" = Darwin ] && ! { xcode-select -p >/dev/null 2>&1 && clang --version >/dev/null 2>&1; }; then
    echo "Apple's free Command Line Tools are needed once, to compile the game on this Mac."
    echo "A window asks to install them now. When it has finished, start Play.command again."
    xcode-select --install
    exit 1
fi
if [ "$1" != --text ] && [ "$(uname)" = Darwin ]; then
    bash program/launcher/build.sh && open "GA+ Recomp.app" && { echo "The launcher is open. This window can be closed."; exit 0; }
    echo "The launcher did not open; this menu does the same."
fi
. program/games.sh                         # STOCK, JP, EN: the game codes, V..: their numbers in the program; TWO, ACE: the version numbers
. program/settings.sh
load_settings
next() { echo $(( $1 % $2 + 1 )); }        # next value of 1..max
SCREENS=("" "Window, 16:9 (1280 x 720)" "Window, 4:3 (960 x 720)" "Full screen, widescreen" "Full screen, 4:3")
TEXTS=("" "Stock" "Anime Colors" "Anime Colors, sharp (more memory)")
COUNTS=("" "Off" "Top right" "Top left" "Bottom left" "Bottom right")

play() { bash program/play.sh; load_settings; }

while true; do
    SCREENS[1]="Window, 16:9 (${SIZE} pixels high)" SCREENS[2]="Window, 4:3 (${SIZE} pixels high)"
    AA_TEXT="${AA}x"; [ "$AA" = 0 ] && AA_TEXT=Off
    echo
    echo "  GA+ Recomp for Mac (test version)"
    echo
    echo "  Enter  PLAY"
    case $GAME in ace) T="Grand Adventure+ Saving Ace $ACE";; two) T="Grand Adventure+ $TWO";; *) T="Grand Adventure (stock)";; esac
    echo "  1  Game:       $T"
    if [ $GAME != stock ]; then
        [ $VOICE = jp ] && T=Japanese || T=English
        echo "  2  Voices:     $T"
        case $INTRO in gbr) T="Grand Battle! Rush";; gb) T="Grand Battle (4Kids)";; none) T="None (straight to the title)";; *) T="Grand Adventure";; esac
        echo "  3  Opening:    $T"
    fi
    echo "  4  Display:    ${SCREENS[$SCREEN]}"
    echo "  5  Resolution: ${RES}x of the console's"
    echo "  6  Smoothing:  $AA_TEXT"
    echo "  7  Textures:   ${TEXTS[$TEXT]}"
    echo "  8  Counter:    ${COUNTS[$COUNT]}"
    [ $SOUND = 1 ] && T=On || T=Off
    echo "  9  Sound:      $T"
    [ $CARD = 1 ] && T="graphics card (slower on Intel graphics)" || T="processor"
    echo "  0  Models by:  $T"
    echo "  s  Save file:  $(python3 -I -X utf8 program/launcher/cards.py list | python3 -I -X utf8 -c 'import json, sys; print(json.load(sys.stdin).get("active", "?"))')"
    echo "  q  Close"
    echo
    printf "  A number changes that line: "
    read -r KEY || exit 0
    case $KEY in
    "") play;;
    1) case $GAME in ace) GAME=two;; two) GAME=stock;; *) GAME=ace;; esac;;
    2) [ $VOICE = jp ] && VOICE=en || VOICE=jp;;
    3) case $INTRO in gbr) INTRO=gb;; gb) INTRO=ga;; ga) INTRO=none;; *) INTRO=gbr;; esac;;
    4) SCREEN=$(next $SCREEN 4);;
    5) RES=$(next $RES 4);;
    6) case $AA in 0) AA=2;; 2) AA=4;; 4) AA=8;; *) AA=0;; esac;;
    7) TEXT=$(next $TEXT 3);;
    8) COUNT=$(next $COUNT 5);;
    9) SOUND=$((1 - SOUND));;
    0) CARD=$((1 - CARD));;
    s|S) python3 -I -X utf8 program/launcher/cards.py next >/dev/null;;
    q|Q) exit 0;;
    esac
    save_settings
done
