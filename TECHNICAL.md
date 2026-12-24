# How Grand Adventure+ Recomp works

`python -I build.py` lifts every function of the stock GA_US main.dol to C (`lift.py` -> `out/`), compiles it with gcc in WSL and
runs `test.c`. Nothing is downloaded or installed; ga_decomp is only read.

- `lift.py`  PowerPC/Gekko -> C, one `f_ADDRESS(CPU*)` per function; jump tables from data words that point into the function.
- `ppc.h`    CPU state, big-endian guest memory (24 MB), flag and paired-single helpers.
- `test.c`   compares lifted math, string, memmove, qsort, atoi and sprintf with the host C library.

State 2026-12-22: all 9562 functions translate; `test.c` passes. `python -I build.py --boot` runs the game from __start with the
stock US disc image (`Archive/stock_isos`, read only): OSInit and the SDK libraries start, main() runs, 5 guest threads run, 16 disc
reads (oga2.apf, oga_bgm.afs, eventeng.afs) succeed, and the main loop keeps completing frames with no picture, sound or input.
`BOOT_SECONDS` sets the time limit; `| python -I whois.py` names disc files and functions in the report.

- `runtime.c`  guest threads (one host stack per OSContext; SelectThread saves with setjmp), interrupts (VI, DI, ARAM, DSP),
  decrementer alarms, disc drive, audio memory, the audio processor's "task started" reply.
- `devices.h`  register polls that must finish (DSP, ARAM, AI) and the hand-off to `exi.c`.
- `exi.c`      the expansion bus: a memory card in slot A (a raw card image, `MEMCARD`) and the SRAM and clock.
- `hle.txt` / `hle.c`  functions replaced or wrapped by PC code (`+name` wraps): OSReport, OSLoadContext, OSInitContext
  (fn_801F75E0), DSPAddTask, GXDrawDone.

Stand-ins that are NOT real behaviour: GXDrawDone returns at once and drawing is discarded; no sound device in tests; no controller; no memory
card; time is counted in polls, not real time (frames run far faster than 60 per second). Not tested: OSExitThread/cancel.

## Games: stock or Grand Adventure+

The program carries no game code or data. On the launcher's Games/Saves tab you point at your own discs; each is checked at once
(game, version, main.dol, size) and Install takes in everything the correct discs allow (`library.py`):

| Disc | Adds |
|---|---|
| Grand Adventure (US) | the stock game; needed for everything else |
| Grand Battle! Rush (Japan) | 0.165.0 with Japanese or English voices, the Rush opening |
| Grand Battle! 3 (Japan), with Rush | Saving Ace 0.165.1 (Japanese voices include Ace and Ohm) |
| Grand Battle (US) | the 4Kids opening |

- The packaged patcher is run once per edition and voice (Saving Ace as an upgrade of the 0.165.0 image just made), never its
  source. Its four fingerprints must match. The images are taken apart into `installed/files` (each file once) and deleted.
- Only `movie/oga2op.sfd` depends on the opening, so `library.compose` puts any opening with any patched game: it writes
  `installed/current.disc`, a list of which file lies where on the disc, which `runtime.c` reads in place of an image.
- main.dol differs between Japanese and English voices only; `gamesetup.py` translates and compiles it into `builds/<code>/`.
- The save data is the same in every build, only its game code differs (GOQE stock, GOXE Grand Adventure+): `memcard.fit` gives
  the save on the active card the code of the build being started. A card holding one save for each asks which to use.
- `"GA+ Recomp.exe" --install` presses Install at once; `--play` starts the game chosen last.
- The discs are not needed to play. A newer patcher makes Install available again.
- A patched main.dol keeps new code in added sections and branches into it from the middle of stock functions; `lift.py`
  follows those branches, so hook code becomes part of the function it patches.
- `python -I package.py` copies the program, the exe and the packaged patcher into `dist/GA+ Recomp`.
- Needed on the PC: Windows, and MinGW gcc in `mingw64` beside the program or in `Tools/mingw/mingw64` (WinLibs GCC 16.2.0,
  not copied by `package.py`): the game is then a Windows program, `builds/<code>/boot.exe`. Without it the older way is
  used: WSL (Ubuntu-24.04) with gcc and the GL and X11 libraries WSLg provides, at most 60 pictures a second.
- Function names and the host code's addresses come from the stock US game; other releases of the game will not work.

## Seeing the picture

    python -I build.py --boot --frames 100,600     # saves frames/NNNNNN.fifo + .ram (game data: do not share)
    python -I render.py frames/000600              # writes frames/000600.png  (--log lists the draw calls)

`gx.c` records every write to the graphics FIFO port; `render.py` decodes it and rasterises one frame in software (about 5 s
for a menu screen). Frame 600 shows the "no Memory Card in Slot A" prompt, correct by eye (not compared with Dolphin). Not
modelled: lighting, indirect textures, fog, mipmaps, copies to texture, culling, scissor. This is an inspection tool, not a
real-time renderer; 3D scenes will need the missing parts.

## Playing it

Double-click `GA+ Recomp.exe` (made by `python build_exe.py`; `Play.bat` runs the same launcher from source).
The exe holds the launcher only: the translator and runtime sources stay beside it. Rebuild it after changing the
launcher, the chooser, the adapter or sound code. The launcher sets internal resolution (1x-6x of 512x448), window size and
the frame rate cap, starts the chosen game, plays its sound and forwards gamepads.

- `GA_Game.ico`  the icon of the game's own window (`plat_window`); `GA_Recomp.ico` is the launcher's.
- `look.py`  the launcher's style, after the patcher's; `gui_art.py` is a copy of the patcher's art file (copy it again if that changes).
- `gpu.c`   live window (X11 + OpenGL through WSLg on the graphics card): C version of `render.py`, plus basic lighting,
  culling, copies to texture, draw batching and widescreen.  `input.c`  controller 1.  `run.sh`  starts the built game.
- Display: full screen widescreen (checked at 3440x1440), full screen 4:3, or a window in 4:3, 16:9 or 21:9 (`WINDOW=1280x720 WIDE=1`). Widescreen shows more 3D at the
  sides and keeps 2D in the 4:3 middle; full-width draws are stretched. The Widescreen setting in Grand Adventure+'s own
  Options (Off / 3D / 3D+2D on a console) is changed for the PC by `own_widescreen` in `lift.py`: it no longer squeezes anything and
  offers Off / On, where On stretches the 2D over the whole width (`hle_thunk_FUN_80411aa8` in `hle.c`, `spread` in `gpu.c`).
  Its help line reads "Stretch 2D elements." (`helpline.py` cuts the letters from the player's installed game into `installed/helpline.bin`,
  which `texture_for` in `gpu.c` puts in place of the old picture).
- Reached: title, main menu, Grand Adventure sea map and dialogue, Grand Battle > Versus > Single Player, settings,
  character select, stage select, and the 3D fight intro.
- A Versus fight runs (health bars, timer, both fighters). Not yet played by hand.
- Sound: `audio.c` does the audio processor's MusyX job (voices, ADPCM/PCM, volumes) and raises the 5 ms audio interrupt;
  without it the fight intro waited forever. The launcher plays it (`speaker.py`); `WAV=file` records it.
  Not done: reverb/chorus, 3D delay, filter, compressor. Loud passages clip (0.6% of the movie). Not listened to by a person.
- Controllers: keyboard; an XInput pad (controller 1); the GameCube adapter (WUP-028 with the WinUSB driver that
  Dolphin's Zadig step installs; `gcadapter.py`), ports 1-4 with rumble. Close Dolphin first: one program at a time.
  `python padtest.py` checks the path without hardware. No real pad or adapter has been tried yet.
- Speed: the Versus fight tried (Luffy against Crocodile) holds about 60/s at 1x and at 3440x1440 widescreen on a
  GTX 1080 Ti, with dips around loading; other stages and fighters are unmeasured. Three threads: game, renderer
  (`gx.c`), and one that only puts pictures on screen (`gpu.c`). `PROF=frame,count` + `python3 profile.py` in WSL
  samples where time goes (`prof.c`).
- Depth textures: the game resets the depth buffer in mid-frame with a full-screen rectangle whose depth comes from a texture
  (BP 0xF4/0xF5). `gpu.c` has a second shader for those draws (`ZTEX`). Without it the ultimate attacks' scenes were hidden behind black.
- The threads share pictures through fences (`after` in `gpu.c`). Without them a picture could be shown half cleared to black.
- Frame counter: `COUNTER=1-4` (corner), drawn by the presenter thread on the window (`counter` in `gpu.c`). GAME = frames the game
  finished, TOTAL = pictures shown with the ones made in between, SHOWN = with a cap of 30.
- Replacement pictures go to the graphics card for at most about 3 ms a frame (`PIC_BUDGET`); the game's own texture shows until then.
- The opening movie plays. No lines/points, fog, indirect textures, mipmaps.

## Crash logs
The launcher keeps the last 400 lines the game printed and writes them to `crash_logs/` when the game ends with an exit code other than 0,
or is closed while it is not responding (`crash_log` in `launcher.py`). `boot.c` prints what goes in: `trap` for the game's own checks,
`on_crash` for a Windows exception, and `watch`, which speaks up after 10 seconds without a finished frame.

Game threads run on 64 host stacks. A thread that has ended gives its place back in `thread_savepoint` (`runtime.c`); loading and saving start
threads at ever new addresses. The game thread naps while nothing is runnable, but never inside an interrupt: that starved the sound while saving.

## The compiler
`package.py` puts a small part of the winlibs GCC (about 80 MB of 950) into the package as `mingw64/`: it asks the compiler which programs,
DLLs, headers and libraries it uses for our sources, so the list follows changes. With it the package needs nothing else on a PC
with 64-bit Windows 10 or 11 but the player's discs. The assembler and linker only read paths in the PC's own language, so
`gamesetup.folder_trouble` refuses other folders with a message. Licences: `mingw64/NOTICE.txt`, `gpl.7`.

## Save files
The Games/Saves tab keeps up to five named save files in `saves/` (New, Import, Rename, Delete); a new player gets "Save 1"
at once. The first added is on top and is the
default until another is picked; the last pick is remembered. The selected one is in slot A at the next Play. They are ordinary raw memory card images, so a Dolphin
`MemoryCardA.USA.raw` can be imported (the copy is used, the original stays as it was). Importing a single save (`.gci`)
makes a new file that holds just that save. A deleted one is moved to `saves/deleted`. Each works in every build, see above.

At the start the game reads the card out of sight (`AUTOLOAD=1`, `startup_hide` in `runtime.c`): that step (`fn_8016CC40`,
mode 3 step 0) runs unpaced, without picture or sound, and its "no save, cancel load?" is answered Yes in `input.c`. If it is
not through after 40 s of game time it is shown after all.

## Developer credits
The Play tab's tick (`LOGOS`) works in any build. The logos are always 4:3; their background colour fills the sides (`only43` in
`gpu.c`). The opening movie is always 4:3 too, with black sides. The patcher takes the logos out by cutting their timers and brightness in 24
instructions (`LOGOS_CUT` in `lift.py`); those are compiled both ways, the full ones read from the installed stock game.

## Frame rates above 60

Launcher: "Set frame cap (increases latency above 60)" enables the cap list: 30 and 60 use the game's own pictures, the ones under
"Generated frames" add in-between pictures. Unticked (the default), the game's own 60 are shown.
Every choice on the Play tab is remembered as soon as it is made (`launcher.json`).

The game always runs its logic 60 times a second. With a cap above 60 (native Windows build only) `interp.h` records each
game frame's transformed vertices, states, copies and clears, and a drawing thread replays the newest one at the monitor's
pace with every vertex part of the way from where the same draw had it the frame before.
- Draws are paired by textures, state and vertex indices, in order; geometry written straight into the stream (sprites,
  particles) by textures, size and order. Unpaired draws, and those that jump more than 1/8 of the screen, are not blended.
  A stored mesh counts as jumped only if every corner did: neighbouring floor strips must be blended alike or gaps open.
- The picture is one game frame (17 ms) later than at 60. Texture animations step at 60; text and menus that move blend.
- `FPS` cap (0 = monitor), `plat_win.c` window, fibers and pipes. The WSLg window never showed more than about 50 a second.

## Textures

`RECOLOUR=<file>` (launcher: Textures) recolours the game's textures as they are decoded (`diffs.h`). "Anime Colors" is
`textures/anime_colors.bin`: differences (XOR) to 326 textures of the disc and of both GA+ games, the same result the patcher's Textures
option writes into its ISO, after the texture mod by Remote_Performer2021. Made by `Tools/Patcher_source/texture_mod/mkrecomp.py`.
`RECOLOUR_STOCK=1` with the stock game adds those Grand Adventure+ has its own look for (Smoker). Nothing to reinstall.

`TEXTURES=<folder>[,<folder>]` draws replacement pictures in place of the game's textures: PNG files named the way Dolphin
names custom textures (`texpack.h`). The launcher uses it together with
`RECOLOUR` for "Anime Colors, sharp": `sharp.py` copies the pictures from the player's own download of the mod to `sharp_textures`,
also under the names Grand Adventure+ has for some, with Smoker's in `stock_only`. They are never shipped. Three
threads unpack the pictures (about 500 MB of memory at first, handed to the graphics card as they are used).

## Edges

`AA` (launcher: Edge smoothing, 4x by default) draws with several samples a pixel, so ropes and birds thinner than a pixel do
not break into dashes. Flat pictures shown once (logos, menus) are never repeated at their border, whatever the texture asks
for: the stock title logo asks for repeat, which drew its bottom row as a thin line above it.
