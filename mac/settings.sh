# The player's choices, for play.sh and Play.command.  The launcher (launcher/launcher.m) reads and writes the same file.
#   GAME ace two stock    VOICE jp en    INTRO gbr gb ga none    SCREEN 1 window 16:9, 2 window 4:3, 3 full wide, 4 full 4:3
#   SIZE height of the window in pixels    RES times the console's    AA samples    TEXT 1 stock, 2 Anime Colors, 3 and sharp
#   COUNT 1 off, 2 top right, 3 top left, 4 bottom left, 5 bottom right    SOUND 0 1    VOLUME 0-100    CARD 1 models by the graphics card
load_settings() {
    GAME=ace VOICE=jp INTRO=gbr SCREEN=1 RES=2 AA=2 TEXT=1 COUNT=2 SOUND=1 CARD=0 VOLUME=100 SIZE=720
    [ -f settings.txt ] && . ./settings.txt
}
save_settings() {
    printf 'GAME=%s\nVOICE=%s\nINTRO=%s\nSCREEN=%s\nRES=%s\nAA=%s\nTEXT=%s\nCOUNT=%s\nSOUND=%s\nCARD=%s\nVOLUME=%s\nSIZE=%s\n' \
        "$GAME" "$VOICE" "$INTRO" "$SCREEN" "$RES" "$AA" "$TEXT" "$COUNT" "$SOUND" "$CARD" "$VOLUME" "$SIZE" > settings.new && mv settings.new settings.txt
}
