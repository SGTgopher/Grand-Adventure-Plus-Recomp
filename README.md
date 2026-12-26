# Grand Adventure+ Recomp

A Windows version of *One Piece: Grand Adventure* (GameCube, USA) and of the fan mod *[Grand Adventure+](https://github.com/SGTgopher/Grand-Adventure-Plus)*. It is a recompilation, not an emulator: the game program on your own disc is translated to C and compiled into a Windows program on your PC. An experimental Mac version can be made from it.

**It contains no game files.** You need your own copies of the games. Everything the game needs is made on your PC from your discs.

## What it does

- Plays the stock game, Grand Adventure+ 0.169.0 and the Saving Ace edition 0.169.1. Changing the version or the voices takes effect at the next start, nothing has to be made again
- Full screen in widescreen or 4:3, or a window in 4:3, 16:9 or 21:9, at your monitor's resolution, with edge smoothing
- Three renderers: Direct3D 11 (the default), Vulkan and OpenGL
- Frame rates above 60, with a cap of 75, 90, 100, 120, 144, 165, 240 or your monitor's rate, in two ways:
  - **Interpolated**: extra pictures are made between the game's own 60, everywhere in the game
  - **Native (experimental)**: in fights the game itself draws every picture, each for its own moment. Menus and cutscenes stay at 60, and the processor has more to do
- A menu bar in the game window: pause, next frame, screenshots, restart, volume, and the display and graphics settings. In full screen it comes up when the mouse touches the top edge
- Nearly every setting can be changed while playing, in that menu or in the launcher; only version, voices, opening movie, developer credits and save file need a restart
- Models are transformed and lit by the graphics card
- Optional frame counter in a corner of your choice: the game's own frames, and the total with interpolated ones
- **Textures**: the game's own, or **Anime Colors**, colours based on the texture mod by Remote_Performer2021, applied to the textures from your own disc at their original size. If you have downloaded that mod, the launcher can add it for the full-size pictures (see below)
- A 7th costume for Luffy in Grand Adventure+, contributed by Remote_Performer2021, with every Textures setting. (The stock game has no 7th costume; there, Anime Colors puts that outfit on his costume 5.)
- Japanese or English voices and a choice of opening movie (Grand Adventure+), or none (every build)
- Keyboard, XInput gamepads, and the GameCube controller adapter with rumble
- Save files you can import from Dolphin (`.raw` cards or a single `.gci`); one save works in every build

## What you need

- 64-bit Windows 10 or 11 and a graphics card with OpenGL, Direct3D 11 or Vulkan 1.3 (developed and tested on a GTX 1080 Ti only)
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
3. On the **Play** tab, choose the version, voices and the rest, then press **Play**. The **Graphics** tab has the display settings, renderer and frame rate, the **Saves** tab your save files. The discs aren't needed any more.

### Full-size Anime Colors

The Anime Colors that come with the program are as sharp as the original game. The [*One Piece Grand Adventure Texture Mod*](https://www.reddit.com/r/OnePiece/comments/1jkc79t/one_piece_grand_adventure_texture_color_mod/) by Remote_Performer2021, which they are based on, has larger pictures. It is not included here. Download it from the [release post](https://www.reddit.com/r/OnePiece/comments/1jkc79t/one_piece_grand_adventure_texture_color_mod/), then press **Add full-size mod...** under Textures on the Play tab and choose the file (`.rar`) or its unpacked folder. That adds **Anime Colors, sharp** to the Textures choices. It works with every build, and Grand Adventure+ keeps its own Smoker.

### GameCube adapter

For the GameCube adapter, install the WinUSB driver the way Dolphin's guide describes (Zadig), and close Dolphin first.

### Mac (experimental)

There is no separate download. Install the games with the Windows program first. Then press **Make a Mac folder...** on the **Discs** tab: it makes a folder of about 2 GB with your installed games, for you to copy to the Mac. The Mac compiles its own program from it, which takes several minutes, once. `READ ME FIRST.txt` in the folder explains the steps.

- For Intel Macs with macOS 11.3 or later; tried on one 2017 MacBook Pro. Macs with Apple silicon need Rosetta, and nobody has tried that yet.
- It has its own launcher and menu bar, save files, and DualSense and DualShock 4 support. It draws with OpenGL at the game's own 60 pictures a second.
- The folder holds your game data: keep it to yourself.

## If the game crashes or freezes

The launcher keeps a text file about it in the `crash_logs` folder beside the program (the newest ten); the **Saves** tab lets you choose another folder. After a freeze, close the game first. The file says what the game did last and which settings were on; it holds no game data and is never sent anywhere. Attach it when you [report a problem](../../issues).

## Known limits

- An early version: menus and Versus fights are tested, but nobody has played through every mode yet.
- Native frame rates are new: fights with two fighters are tested, up to 144 a second. Ultimate attacks and fights with more fighters are not. If something looks wrong, choose Interpolated or Original.
- Direct3D 11 and Vulkan are tested on one NVIDIA card. If the picture is wrong or missing, choose OpenGL and please report it.
- Sound has no reverb or 3D delay. Some special graphics effects, such as fog, are missing.
- Only the discs listed above work, not other regions or versions.

## Source code

Everything is in this repository except the compiler and the patcher program, which are in the release zip. [TECHNICAL.md](TECHNICAL.md) explains how it works. From source: Python 3 with tkinter, MinGW-w64 GCC in `mingw64`, the release zip's `patcher` folder beside the program, then `python launcher.py`. The Mac's own files are in `mac`; `python macfolder.py FOLDER` does what the launcher's button does.

Please don't share the `installed`, `builds`, `frames` or `saves` folders: they hold game data made from your discs.

## License

The program code of Grand Adventure+ Recomp is free software: you can redistribute it and/or modify it under the terms of the [GNU General Public License, version 3](LICENSE), as published by the Free Software Foundation. Copyright (C) 2026 SGTgopher.

It is distributed in the hope that it will be useful, but without any warranty; without even the implied warranty of merchantability or fitness for a particular purpose. See the license for details.

**Not covered by this license:**

- the artwork and icons (`gui_art.py`, `GA_Game.ico`, `GA_Recomp.ico`, `mac/GA_Game.icns`)
- the Anime Colors file (`textures/anime_colors.bin`), based on work by Remote_Performer2021 and shared here with their permission
- the Grand Adventure+ patcher in the release zip, which is a separate program
- the game itself, and anything made from your discs. Please never share those.

One Piece and its characters, names, music and artwork belong to their owners; this license gives no rights to them. Parts by others, and their licenses, are listed in [THIRD-PARTY-NOTICES.md](THIRD-PARTY-NOTICES.md).

## Legal

Unofficial fan project, not affiliated with or endorsed by Bandai Namco, Shueisha, Toei Animation or Nintendo. One Piece and all related characters, names, music and artwork belong to their owners. The Anime Colors file holds only differences to the game's textures and is of no use without them. The release includes a small part of GCC (GPL 3; see `mingw64/NOTICE.txt`).

## Credits

SGT gopher. Luffy's 7th costume and the Anime Colors textures by Remote_Performer2021 ([release post](https://www.reddit.com/r/OnePiece/comments/1jkc79t/one_piece_grand_adventure_texture_color_mod/)).
