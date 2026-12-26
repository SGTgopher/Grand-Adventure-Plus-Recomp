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

The program carries no game code or data. On the launcher's Discs tab you point at your own discs; each is checked at once
(game, version, main.dol, size) and Install takes in everything the correct discs allow (`library.py`):

| Disc | Adds |
|---|---|
| Grand Adventure (US) | the stock game; needed for everything else |
| Grand Battle! Rush (Japan) | 0.169.0 with Japanese or English voices, the Rush opening |
| Grand Battle! 3 (Japan), with Rush | Saving Ace 0.169.1 (Japanese voices include Ace and Ohm) |
| Grand Battle (US) | the 4Kids opening |

- The packaged patcher is run once per edition and voice (Saving Ace as an upgrade of the 0.169.0 image just made), never its
  source. Its four fingerprints must match. The images are taken apart into `installed/files` (each file once) and deleted.
- Grand Adventure+'s two big files are mostly the stock game's: `library.share` keeps only what is new in them, in one shared file, and a list of
  pieces (`pieces.py`; at most a few hundred a file, every md5 checked before the whole file goes). 4.3 GB become 1.5. Older installs are
  converted when their program is made again.
- Only `movie/oga2op.sfd` depends on the opening, so `library.compose` puts any opening with any patched game: it writes
  `installed/current.disc`, a list of which file lies where on the disc, which `runtime.c` reads in place of an image.
- All installed versions become one program, `builds/game` (`gamesetup.build`). `lift.py` translates every main.dol; a function they share is written
  once, one that differs (about 200 of 9,700) once for each version, and `variant` picks at the start. Japanese and English voices differ
  in data only. Code that did not change is not compiled again.
- The save data is the same in every build, only its game code differs (GOQE stock, GOXE Grand Adventure+): `memcard.fit` gives
  the save on the active card the code of the build being started. A card holding one save for each asks which to use.
- `"GA+ Recomp.exe" --install` presses Install at once; `--play` starts the game chosen last.
- The discs are not needed to play. A newer patcher makes Install available again.
- A patched main.dol keeps new code in added sections and branches into it from the middle of stock functions; `lift.py`
  follows those branches, so hook code becomes part of the function it patches.
- `python -I package.py` copies the program, the exe and the packaged patcher into `dist/GA+ Recomp`.
- Needed on the PC: Windows, and MinGW gcc in `mingw64` beside the program or in `Tools/mingw/mingw64` (WinLibs GCC 16.2.0,
  not copied by `package.py`): the game is then a Windows program, `builds/game/boot.exe`. Without it the older way is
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
  sides and keeps 2D in the 4:3 middle; full-width draws are stretched. Exceptions in `draw()` (gpu.c): the sky-colour strips reach out to the sides, weather
  sheets in front of the camera are widened, the captains' bar keeps its place and only its ends go on, a long help line stays 4:3. The Widescreen setting in Grand Adventure+'s own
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

## Sound output
On Windows the game plays its sound itself (`AUDIO=2`, `plat_sound` in `plat_win.c`; `SILENT=1` for tests): a thread that goes before all others, 45 ms in store (more after a gap; `sound_store.h`, shared with the Mac) and 50 ms at
Windows. The store is read up to 0.4 % faster or slower to follow the sound card's clock. The game thread, which makes the sound, runs above normal priority. The log says
`[sound] ... ran out` when something was missed (not in silence). `speaker.py` and the pipe (`AUDIO=1`) are only for WSL now. Eight busy programs at once, 14 s: 29 gaps with the pipe, none with this.

## Crash logs
The launcher keeps the last 400 lines the game printed and writes them to `crash_logs/` when the game ends with an exit code other than 0,
or is closed while it is not responding (`crash_log` in `launcher.py`). `boot.c` prints what goes in: `trap` for the game's own checks,
`on_crash` for a Windows exception, and `watch`, which speaks up after 10 seconds without a finished frame.

Game threads run on 64 host stacks. A thread that has ended gives its place back in `thread_savepoint` (`runtime.c`); loading and saving start
threads at ever new addresses. The game thread naps while nothing is runnable, but never inside an interrupt: that starved the sound while saving.
A sound buffer is played only after the game has seen the interrupt for the last one (never twice), and up to 150 ms is caught up (gently: the music decoder must keep pace) after a
slow moment. Disc reads run on their own thread. `speaker.py` keeps 80-100 ms waiting and adds or drops one sample a block to follow the
sound card's clock.

## The compiler
`package.py` puts a small part of the winlibs GCC (about 80 MB of 950) into the package as `mingw64/`: it asks the compiler which programs,
DLLs, headers and libraries it uses for our sources, so the list follows changes. With it the package needs nothing else on a PC
with 64-bit Windows 10 or 11 but the player's discs. The assembler and linker only read paths in the PC's own language, so
`gamesetup.folder_trouble` refuses other folders with a message. Licences: `mingw64/NOTICE.txt`, `gpl.7`.

## Save files
The Saves tab keeps up to five named save files in `saves/` (New, Import, Rename, Delete); a new player gets "Save 1"
at once. The first added is on top and is the
default until another is picked; the last pick is remembered. The selected one is in slot A at the next Play. They are ordinary raw memory card images, so a Dolphin
`MemoryCardA.USA.raw` can be imported (the copy is used, the original stays as it was). Importing a single save (`.gci`)
makes a new file that holds just that save. A deleted one is moved to `saves/deleted`. Each works in every build, see above.

At the start the game reads the card out of sight (`AUTOLOAD=1`, `startup_hide` in `runtime.c`): that step (`fn_8016CC40`,
mode 3 step 0) runs unpaced, without picture or sound, and its "no save, cancel load?" is answered Yes in `input.c`. If it is
not through after 40 s of game time it is shown after all. The menu sound of that answer would ring on into the opening: voices that
play in the unseen part stay silent until they end (`silenced` in `audio.c`). The game goes on only when the window has shown its first,
black picture (`window_up`), so no sound comes before there is a window.

Opening movie "None" (`INTRO=0`): `hle_fn_8016CC40` puts a step that has already ended in the movie's place, with the movie's own
ending, which sends the game to the title. The title's idle timer, which would show the movie again, starts the title over.

## Developer credits
The Play tab's choice (`LOGOS`) works in any build. The logos are always 4:3; their background colour fills the sides (`only43` in
`gpu.c`). The opening movie is always 4:3 too, with black sides. The patcher takes the logos out by cutting their timers and brightness in 24
instructions (`LOGOS_CUT` in `lift.py`); those are compiled both ways, the full ones read from the installed stock game.

## Frame rates above 60

Launcher: Frame rate on the Graphics tab. Original (30 or 60) shows the game's own pictures. Interpolated adds in-between pictures, this section. Native has the game draw more of them in fights,
see "Native frame rates" below. Frame cap goes for both; it is held to the monitor's rate.
Every choice is remembered as soon as it is made (`launcher.json`).

The game always runs its logic 60 times a second. With a cap above 60 (native Windows build only) `interp.h` records each
game frame's transformed vertices, states, copies and clears, and a drawing thread replays the newest one at the monitor's
pace with every vertex part of the way from where the same draw had it the frame before.
- The vertex shader does that (`card_blends`): the card gets each game frame's vertices once and, per vertex, the place of its partner
  in the frame before, which it still has as a buffer texture. Needs OpenGL 3.1; `CARD_BLEND=0`, or a card without it, uses the
  processor as before (`blended`). Same picture either way (compared pixel by pixel). In a fight at 3440x1440, 100 a second,
  8x, the drawing thread went from about 420 to 130 ms of processor time a second.

## Geometry on the graphics card
`mesh.h` (needs OpenGL 3.3; `CARD_GEOMETRY=0` or an older card: `draw()` on the processor as before). The game draws about 6,500 short strips
a frame, in runs inside its display lists; `mesh_run` takes a run as one mesh. Meshes that have not changed for a few frames stay on the
card unpacked (90 % of the vertices in a fight); the others, mostly the fighters, which the game reshapes itself, are sent each frame. A draw is a mesh and
a copy of XF memory (matrices, lights, texture generation), now and a frame ago; the vertex shader is `transform()`, `lit()` and the
blending in one. Vertex data is checked by hash once a frame and again after every copy to texture: fighters are reshaped between their shadow and
themselves. 2D, single quads, geometry written into the stream and the weather sheets stay in `draw()`, whose widescreen rules read finished positions.
With it every frame is recorded first, also at 60 (`RECORDS`). `MESHLOG=1` prints counts. Checked by recording the same frame both ways in one run and
comparing the pictures, with and without in-between ones.
- Draws are paired by textures, state and vertex indices, in order; geometry written straight into the stream (sprites,
  particles) by textures, size and order. Unpaired draws, and those that jump more than 1/8 of the screen, are not blended.
  A stored mesh counts as jumped only if every corner did: neighbouring floor strips must be blended alike or gaps open.
- The picture is one game frame (17 ms) later than at 60. Texture animations step at 60; text and menus that move blend.
- `FPS` cap (0 = monitor), `plat_win.c` window, fibers and pipes. The WSLg window never showed more than about 50 a second.

## Renderers
`RENDERER=d3d11` (launcher: Renderer, its default) draws with Direct3D 11; otherwise, or where that cannot start, OpenGL. OpenGL is built into `gpu.c`; any other
layer is a table of functions, `card.h`, that recorded frames are played into (`replay_card` in `interp.h`). `card_d3d11.c` is the first, its shaders are
`card_shaders.h`, compiled at the start by Windows' own d3dcompiler_47.dll. A Vulkan layer would fill the same table.
- `RENDERER=vulkan`: `card_vulkan.c`, Vulkan 1.3 (GeForce 900 and Radeon RX 400 or later, roughly). The driver brings vulkan-1.dll. The shaders are `card_vulkan.glsl`, made into
  `card_spirv.h` beforehand by `devtests/renderer/mkspirv.py` (glslang), which also takes the mesh functions from `mesh.h` and cuts `card_vk.h` from the Khronos headers.
- Every setting of the colour stages gets a pixel shader of its own, made in the background; until then one general shader draws the same (`CARD_SLOW=1`: only that one).
- Textures never change once made: a changed one gets a new number, and the old one goes when no recorded frame uses it (`drop`).
- The window is a flip-model swap chain. A picture is begun when Windows says it will take one (`ready`). Of a covered window, or with the monitor
  asleep, Windows takes only 1 to 4 a second; then each game frame is drawn unseen, so that the game's copies of its picture are still made.
- The log has a `[card]` line every 5 seconds: time between pictures, refreshes missed, the card's time for one picture.
- Compared by drawing the same recorded frames with both in one process: `devtests/renderer/twin.py`.

In-between pictures, both renderers: the moment a picture is for goes on by even steps of the screen (`picture_time`, Direct3D), and lies 2 ms further back
(`CUSHION`), so that a game frame that comes a little late no longer makes everything stand still for a picture. `PACELOG=1` prints how even the steps are.

## Native frame rates above 60 (experimental, `FPS=<pictures a second> NATIVE=1`)
`realdraw.c`; off without NATIVE, and then the game does exactly the same as without it (memory and sound compared), for 5 % more processor time. It can be switched while playing (`real_cap`, set by `set_rate`).
- The game's main loop (8007F1C0) is: show and wait (8025A544), draw (80258EE8, 8007F4BC), then one step (80258F6C and the calls after it) of a 60th of a second. The step leaves all joints and
  cameras as matrices in memory; drawing only reads them and works out skins, shadows and what is in view.
- In a fight the loop's own drawing is left out (`real_skips`). After each step (`real_step`, hooked on 80252030): `look` lists the numbers it changed; for every picture `go_to` puts them where they
  are at that moment (joints and cameras are turned, not slid), the game draws, `go_back` puts them back. Any rate works, 75 as well as 100: the moments are taken from the clock.
- Which places hold numbers is not guessed: every floating point load made while drawing marks its place (`rfl` in ppc.h, `is_float`); only places marked in the last few pictures are moved. Guessing by
  value, and marks from the step, both ended in stops: indices and reused memory look like numbers.
- The marks are one byte, the number of the picture that read the place. All of memory is swept in 128 pictures, or marks 256 pictures old would look new; and they are cleared when a fight begins.
- While a picture is drawn no other thread of the game runs, only the sound's interrupts (`guest_poll`).  What the drawing wrote itself is left alone.
- A place that moved more than 2.5 or turned more than 120 degrees in a step is not moved in between; a camera that jumps shows the step itself.
- The renderer is told by BP register EF = 5EA1 that the loop's own copy to the screen does not count.  (The game sets that register itself at the start: any value but 0 was wrong.)
- A drawing may spoil what it was given, because the game draws only once a step: the lengths of the health and ultimate bars (HUD +0x1730, +0x17A8) read "full" or "empty" after it, and a second
  picture of the same step showed that. They are put back after every picture (`keep_bars`, `put_bars`).
- Memory changes hands: a new object can get, in the same step, the memory of one whose numbers were being moved, and its empty links (0) looked like numbers on their way to 0. So whenever
  the game gives out a block (`802BC2C4`, hooked in hle.c) `real_new` forgets which places in it were numbers.
- If there is no time for a picture it is left out, so that the game never runs late.
Measured (i7-7700K, GTX 1080 Ti, 100 Hz): a picture takes 2.2 to 5 ms of the game's thread, `look` 0.3 ms; 75 and 100 held in fights of two minutes, also at 3440x1440 with 8x; 120 and 144 held
as well when the test did not wait for the 100 Hz screen (141 to 144). On a screen slower than the cap the renderer waits for it, so the cap is held to the monitor's rate.
`REAL_STILL=1`: every picture shows the step itself (test).  Not done: menus and cutscenes.  The picture is one step behind, like the in-between ones.

## Settings while playing, and the menu
The launcher sends `S scale wide w h full aa fps show counter look volume native` on the game's input (`settings_now` in `launcher.py`); `gpu_settings` takes it and
`settings_apply` changes over at the end of a frame, while the drawing and showing threads pause. `RECOLOUR` and `TEXTURES` are always given, `LOOK` says
whether they show. Version, voices, opening movie, credits and save file are read at the start only.
The window has a thread of its own (`plat_win.c`), so an open menu or a dragged window does not stop the game. In full screen the menu lies in a second
window; while it shows, the game's is one row taller than the screen, or the card would show it directly and nothing could lie over it. The menu tells
the launcher what changed on the game's output: `[set] ...`, `[shot] w h file`, `[open]`, `[restart]`. Pause is `pause_here` in `runtime.c`.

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

## Mac version
One source for both: what differs stands behind `PLAT` (anything but Windows with `plat.h`) or `__APPLE__`; `mac/` holds what only a Mac needs. `plat_mac.m` is the window, menu bar, controllers and sound, `plat_posix.c`
the fibers (x86-64 assembly), `plat_test.c` a stand-in for tests on Linux, `launcher/` the Mac's launcher. `macfolder.py` puts them together with the translated game code (`builds/game/out`), the installed files
and a disc list for every choice of game, voices and opening. On the Mac `build.sh` compiles that with Apple's Command Line Tools. The renderer is OpenGL 4.1, with a shader of its own for each material (`special.h`),
and the game does not wait for the drawing (`LATER`).
