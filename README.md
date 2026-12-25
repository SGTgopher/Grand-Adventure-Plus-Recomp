# Grand Adventure+ Recomp

A Windows version of *One Piece: Grand Adventure* (GameCube, USA) and of the fan mod *[Grand Adventure+](https://github.com/SGTgopher/Grand-Adventure-Plus)*. It is a recompilation, not an emulator: the game program on your own disc is translated to C and compiled into a Windows program on your PC.

**It contains no game files.** You need your own copies of the games. Everything the game needs is made on your PC from your discs.

## What it does

- Plays the stock game, Grand Adventure+ 0.169.0 and the Saving Ace edition 0.169.1. Changing the version or the voices takes effect at the next start, nothing has to be made again
- Full screen in widescreen or 4:3, or a window in 4:3, 16:9 or 21:9, at your monitor's resolution, with edge smoothing
- Optional generated in-between frames above 60 a second
- A menu bar in the game window: pause, next frame, screenshots, restart, volume, and the display and graphics settings. In full screen it comes up when the mouse touches the top edge
- Nearly every setting can be changed while playing, in that menu or in the launcher; only version, voices, opening movie, developer credits and save file need a restart
- Models are transformed and lit by the graphics card (OpenGL 3.3; older cards leave it to the processor)
- Optional frame counter in a corner of your choice: the game's own frames, and the total with generated ones
- **Textures**: the game's own, or **Anime Colors**, colours based on the texture mod by Remote_Performer2021, applied to the textures from your own disc at their original size. If you have downloaded that mod, the launcher can add it for the full-size pictures (see below)
- A 7th costume for Luffy in Grand Adventure+, contributed by Remote_Performer2021, with every Textures setting. (The stock game has no 7th costume; there, Anime Colors puts that outfit on his costume 5.)
- Japanese or English voices and a choice of opening movie (Grand Adventure+), or none (every build)
- Keyboard, XInput gamepads, and the GameCube controller adapter with rumble
- Save files you can import from Dolphin (`.raw` cards or a single `.gci`); one save works in every build

## What you need

- 64-bit Windows 10 or 11 and a graphics card with OpenGL (developed and tested on a GTX 1080 Ti only)
- Your own disc images:

| Disc | Adds |
|---|---|
| *One Piece: Grand Adventure* (USA) | the stock game; needed for everything else |
| *One Piece: Grand Battle! Rush* (Japan) | Grand Adventure+ 0.169.0 |
| *One Piece: Grand Battle! 3* (Japan), with Rush | the Saving Ace edition 0.169.1 |
| *One Piece: Grand Battle* (USA) | one more opening movie |

- About 15 GB of free disk space while installing; about 1.5 GB is kept with everything installed

## How to use

1. Download `GA_Plus_Recomp.zip` from the [releases](../../releases/latest) and unzip it into a folder with a plain name, such as `C:\Games\GA+ Recomp`.
2. Run `GA+ Recomp.exe`. On the **Discs** tab, choose your discs and press **Install**. This takes several minutes for each game. Windows may warn about the exe because it isn't code-signed.
3. On the **Play** tab, choose the version, voices and the rest, then press **Play**. The **Graphics** tab has the display settings, the **Saves** tab your save files. The discs aren't needed any more.

### Full-size Anime Colors

The Anime Colors that come with the program are as sharp as the original game. The [*One Piece Grand Adventure Texture Mod*](https://www.reddit.com/r/OnePiece/comments/1jkc79t/one_piece_grand_adventure_texture_color_mod/) by Remote_Performer2021, which they are based on, has larger pictures. It is not included here. Download it from the [release post](https://www.reddit.com/r/OnePiece/comments/1jkc79t/one_piece_grand_adventure_texture_color_mod/), then press **Add full-size mod...** under Textures on the Play tab and choose the file (`.rar`) or its unpacked folder. That adds **Anime Colors, sharp** to the Textures choices. It works with every build, and Grand Adventure+ keeps its own Smoker.

### GameCube adapter

For the GameCube adapter, install the WinUSB driver the way Dolphin's guide describes (Zadig), and close Dolphin first.

## If the game crashes or freezes

The launcher keeps a text file about it in the `crash_logs` folder beside the program (the newest ten). After a freeze, close the game first. The file says what the game did last and which settings were on; it holds no game data and is never sent anywhere. Attach it when you [report a problem](../../issues).

## Known limits

- An early version: menus and Versus fights are tested, but nobody has played through every mode yet.
- Sound has no reverb or 3D delay. Some special graphics effects, such as fog, are missing.
- Only the discs listed above work, not other regions or versions.

## Source code

Everything is in this repository except the compiler and the patcher program, which are in the release zip. [TECHNICAL.md](TECHNICAL.md) explains how it works. From source: Python 3 with tkinter, MinGW-w64 GCC in `mingw64`, the release zip's `patcher` folder beside the program, then `python launcher.py`.

Please don't share the `installed`, `builds`, `frames` or `saves` folders: they hold game data made from your discs.

## Legal

Unofficial fan project, not affiliated with or endorsed by Bandai Namco, Shueisha, Toei Animation or Nintendo. One Piece and all related characters, names, music and artwork belong to their owners. The Anime Colors file holds only differences to the game's textures and is of no use without them. The release includes a small part of GCC (GPL 3; see `mingw64/NOTICE.txt`).

## Credits

SGT gopher. Luffy's 7th costume and the Anime Colors textures by Remote_Performer2021 ([release post](https://www.reddit.com/r/OnePiece/comments/1jkc79t/one_piece_grand_adventure_texture_color_mod/)).
