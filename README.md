# Tiger Woods PGA TOUR 2005 Recomp

<p align="center">
  <img src="docs/images/logo.png" alt="Tiger Woods PGA TOUR 2005" width="360">
</p>

<p align="center">
  <img src="docs/images/course.jpg" alt="Tiger Woods on the 18th at Pebble Beach, in widescreen" width="720">
</p>

<p align="center">
  <a href="https://github.com/Wndwsqrrl/TigerWoods05-recomp/releases/latest"><img src="https://img.shields.io/github/v/release/Wndwsqrrl/TigerWoods05-recomp?include_prereleases&style=for-the-badge&label=Download&color=0f3d26" alt="Download"></a>
  <a href="https://github.com/Wndwsqrrl/TigerWoods05-recomp/releases"><img src="https://img.shields.io/github/downloads/Wndwsqrrl/TigerWoods05-recomp/total?style=for-the-badge&label=downloads&color=0f3d26" alt="Downloads"></a>
  <a href="LICENSE"><img src="https://img.shields.io/badge/License-MIT-0f3d26?style=for-the-badge" alt="License: MIT"></a>
</p>

<p align="center">
  <a href="https://recomplauncher.com"><picture><source media="(prefers-color-scheme: dark)" srcset="https://recomplauncher.com/assets/press/launcher/badge-light.svg"><img alt="Get it on RecompLauncher" src="https://recomplauncher.com/assets/press/launcher/badge-dark.svg" height="48"></picture></a>
</p>

A native Windows, Linux and Android port of the Original Xbox version of *Tiger Woods PGA TOUR 2005*,
made by **static recompilation**: the game's own code is translated ahead of time into C++ and runs
as a normal 64-bit program. No emulator is involved.

**You need your own copy of the game.** No game files are included here or in the downloads, and none
will be provided.

| System | Status |
|---|---|
| **Windows** 10 / 11 | Playable: menus to full rounds, saves, controller or keyboard |
| **Linux** x86_64 | Playable; tested less than Windows |
| **Android** 10+ (64-bit ARM) | Early: tested on one tablet, and speed depends a lot on the device |

## Contents

- [Quick start](#quick-start) · [What's in the download](#whats-in-the-download) · [Requirements](#requirements)
- [Getting your game files](#getting-your-game-files) · [Android](#android) · [Settings](#settings) · [Controls](#controls)
- [PlayStation button prompts](#playstation-button-prompts-optional) · [Importing saves](#importing-ps2--original-xbox-saves) · [Mods](#mods)
- [Known issues](#known-issues) · [Plans](https://github.com/Wndwsqrrl/TigerWoods05-recomp/blob/main/docs/ROADMAP.md) · [Reporting issues](#reporting-issues) · [Building from source](#building-from-source)
- [Acknowledgements](#acknowledgements) · [Licenses](#licenses)

## Features

- True 16:9 widescreen, optional 21:9 on the course, 480p to 4K internal resolution, up to 16x anisotropic filtering
- 60 FPS, with presets for slower and faster PCs, and one that plays as the consoles did
- **PC SETTINGS** in the game's own Options menu; changes apply at once
- Xbox, PlayStation and other controllers, with buttons you can remap and pictures that follow
- Imports PlayStation 2 and Original Xbox saves
- Loose-file and texture mods

| Main menu | PC SETTINGS |
|:---:|:---:|
| ![Main menu](docs/images/main-menu.jpg) | ![PC SETTINGS](docs/images/pc-settings.jpg) |

---

## Quick start

**No launcher, Python or extraction tool is needed.**

1. **Download** the file for your system from [Releases](https://github.com/Wndwsqrrl/TigerWoods05-recomp/releases) and unpack it
   into a folder of its own:
   - Windows: `TigerWoods05-Win64.zip`
   - Linux: `TigerWoods05-Linux-x86_64.tar.gz`
   - Android: `TigerWoods05-Android-arm64.apk` (see [Android](#android))
2. **Run** `tw2005.exe` (on Linux, `./tw2005`).
3. **Choose your disc image** (`.iso` or `.xiso`) when it asks. It is unpacked once into `game_data/`,
   then the game starts. Next time it starts straight away.

You can also put the image next to the program, or drop it on `tw2005.exe`, and it will not ask. If
the unpacking is stopped, choose the same image again and it carries on. The image can be deleted
afterwards.

**With [RecompLauncher](https://recomplauncher.com):** add the folder and pick your `.iso`, `.xiso` or
extracted folder when it asks. It unpacks the game and has all the settings on one screen.

## What's in the download

- **Included:** the game program, its settings file (`tw2005.env`), the save importer, the settings
  for RecompLauncher, and the licences. SDL3 is built in, so there is nothing else to install.
- **Not included:** any game data. Courses, golfers, sound and menus all come from your own disc.

## Requirements

| | |
|---|---|
| Game | Your own *Tiger Woods PGA TOUR 2005* for the Original Xbox, **North American (NTSC-U)** disc. Other regions do not work |
| System | Windows 10 or 11 (64-bit), or 64-bit Linux with glibc 2.38 or newer (Ubuntu 24.04, Fedora 39, ...) |
| Graphics | OpenGL 3.3 |
| Disk | About 3 GB, plus the disc image while it is unpacked. Use an NTFS drive on Windows: on exFAT or FAT the save folder needs 5 GB more |
| Controller | Recommended. A keyboard works too |

## Getting your game files

Dump your Original Xbox disc to an image. Full disc images and trimmed ones (`.xiso`, `.xiso.iso`)
both work. **The PlayStation 2 disc does not**; the program tells you if you picked that one.

If you have the disc's files in a folder already, name it `game_data` and put it next to the program,
so that `default.xbe` is directly inside it:

```
TigerWoods05/
  tw2005.exe          (tw2005 on Linux)
  game_data/
    default.xbe
    Data/
    ...
```

On Linux the file window needs `xdg-desktop-portal` or `zenity`, which most desktops have. Without
them, name the image: `./tw2005 "path/to/image.iso"`.

Saves are kept in `saves/`. To update, unpack the new version over the old one; keep your own
`tw2005.env` if you changed any settings.

## Android

For 64-bit ARM devices with Android 10 or newer and about 3 GB free.

1. Put your `.iso` or `.xiso` on the device.
2. Install `TigerWoods05-Android-arm64.apk`. Android asks you to allow apps from this source.
3. Open the app, tap **Choose disc image** and pick it. It is unpacked once, then the game starts.

If it is interrupted, choose the same image again and it carries on. Uninstalling the app deletes the
game's files and your saves.

## Settings

Open **Options & Extras > PC SETTINGS** in the game. **PRESET** sets the three rows that cost speed:

| Preset | Resolution | Anisotropic filter | 2D upscaler |
|---|---|---|---|
| LOW END PC | 480p | 2x | off |
| BALANCED (default) | 1080p | 16x | 4x |
| HIGH END PC | 1440p | 16x | 4x |

**XBOX / PS2** plays the game as the consoles did: 480p, 4:3, 60 FPS, no filter, upscaler or mods.
Your own settings are kept and come back when you pick another preset. RecompLauncher has it as
**Original Xbox / PS2 mode**.

Everything is saved in `tw2005.env` next to the program, a text file you can also edit. **F11**
switches between a window and borderless fullscreen.

## Controls

Controllers work as on the Xbox, with **Black** on RB / R1 and **White** on LB / L1. Keyboard:

| Key | Button | Key | Button |
|---|---|---|---|
| Arrows | D-pad | Q / E | White / Black |
| W A S D | Left stick (swing) | 1 / 3 | Left / right trigger |
| I J K L | Right stick | Enter | Start |
| Z X C V | A B X Y | Backspace | Back |

<p align="center"><img src="docs/images/controller-settings.jpg" alt="The CONTROLLER page of PC SETTINGS" width="560"></p>

**Change the controller's buttons** in the game: Options & Extras > PC SETTINGS, with **SETTINGS PAGE** on
CONTROLLER. Each row is a button and the one that now does its job; the two swap, so nothing is left
without a button. RecompLauncher has the same list under its advanced options. The button pictures in
the game change with it, except on the loading screen that shows the whole controller.

**Change the keyboard's keys** in RecompLauncher (Controls > Keyboard), or in `tw2005.env` with one line
per button and up to four keys: `RECOMP_KEY_A=Space,Mouse1`. The names are `A` `B` `X` `Y` `WHITE`
`BLACK` `LEFT_TRIGGER` `RIGHT_TRIGGER` `START` `BACK` `LEFT_THUMB` `RIGHT_THUMB`, and `DPAD_`,
`LEFT_STICK_` or `RIGHT_STICK_` followed by `UP`, `DOWN`, `LEFT` or `RIGHT`.

## PlayStation button prompts (optional)

With **BUTTON PROMPTS** on AUTO, the pictures follow the controller of player 1 (port 0) and change
while you play when it changes. Other players' controllers never change them.

The PlayStation pictures come from the PS2 version of the game and are not included. If you own that
disc, make them from it once, in the program's folder (needs Python 3.8 or newer):

```
python scripts/extract_ps2_prompts.py --ps2-iso "Tiger Woods PGA Tour 2005.iso"
```

They go into `assets/prompts_ps/`. Without them a PlayStation controller works normally, with the
Xbox pictures.

## Importing PS2 & Original Xbox Saves

Needs [Python 3.8 or newer](https://www.python.org/downloads/) and no game files. Close the game first.

**In a window:** run `scripts/import_save.cmd` (Windows) or `scripts/import_save.sh` (Linux, with
`python3-tk`). Pick your save, then **Import**. From RecompLauncher, **Import PS2 / Xbox Save** opens
the folder it is in.

**On the command line:**

```
python scripts/import_ps2_save.py "My Save.psu"
python scripts/import_ps2_save.py UDATA
python scripts/import_ps2_save.py "My Save.psu" --inspect    (look, write nothing)
```

| From | What it takes |
|---|---|
| PlayStation 2 | `.psu`, CodeBreaker `.cbs`, Action Replay MAX `.max`, a whole memory card (`.ps2`, `.mcd`), or the raw `BASLUS-21002` folder |
| Original Xbox | A `UDATA` folder, the `45410054` folder in it, one save folder, or a `User 1` file |
| Either | A `.zip` of one of those |

Then start the game and choose the profile on **User Select**.

- A PS2 profile brings its golfer (Game Face, attributes, clothing, equipment), money, legend coins,
  unlocks, career records and tour progress. A round that was suspended on the PS2 is not carried over.
- An Xbox import brings profiles, settings and replays, signed again so this port accepts them.
- A profile goes to the first free slot unless you give one (`--slot 2`). Nothing is overwritten unless
  you say so (`--force`), and what is replaced is kept in `saves/import_backup/`.
- `--json` prints the result as JSON, for other programs.

## Mods

A file in `mods/` replaces the disc file at the same path: `mods/Data/...` stands in for
`game_data/Data/...`. Textures go in `mods/textures/` as `<hash>.png`; `TW05_DUMP_TEXTURES=1` in
`tw2005.env` writes the game's own to `texdump/` under their hashes.

## Known issues

- Rarely, the game stops while starting. Close it and start it again.
- In 16:9, some text, menus or graphics may be off-centre or out of place. Setting **ASPECT RATIO** to 4:3
  avoids it, and a screenshot helps to fix it.
- Online play does not work. EA's servers for the game are gone.
- A broken frame may flash when you leave the demo at the title screen.
- 4K does not hold 60 FPS on every graphics card; 1080p is the default.
- On Android, the touch buttons can cover parts of the menus.
- Windows may warn about an unknown publisher, because the program is not signed.

**[All known issues, what still needs testing, and the plans](https://github.com/Wndwsqrrl/TigerWoods05-recomp/blob/main/docs/ROADMAP.md)**

## Reporting issues

Open an [issue](https://github.com/Wndwsqrrl/TigerWoods05-recomp/issues) with your system, graphics card, what you did and what
happened. On Windows attach `tw2005.log` from the program's folder, right after it went wrong: it is
written anew at each start. Please never attach game files.

## Building from source

The game's code is not in this repository: it is generated from your own `default.xbe` by the
[xboxrecomp](https://github.com/sp00nznet/xboxrecomp) lifter into `recomp_gen/`. Building also needs
CMake 3.20, a C++20 compiler (Visual Studio 2022, GCC 13), and the SDL3 and SDL3_net sources in a
folder named by `TW05_MLB_ROOT`:

```
cmake -S . -B build/win -DTW05_MLB_ROOT=<folder with third_party/SDL and third_party/SDL_net>
cmake --build build/win --config Release --target tw2005
python scripts/package_release.py
```

The last line packs `dist/`. The Android app is built with `android/gradlew -p android assembleRelease` (Android SDK
and NDK).

## Acknowledgements

- [xboxrecomp](https://github.com/sp00nznet/xboxrecomp): the recompiler and the Xbox runtime this is built on
- [xemu](https://github.com/xemu-project/xemu): the Xbox audio and graphics components
- [nxdk](https://github.com/XboxDev/nxdk): reference for the Xbox kernel
- [SDL](https://github.com/libsdl-org/SDL): window, controllers, sound and online sockets

## Licenses

- The code in `src/` and `scripts/`: [MIT](LICENSE).
- `third_party/xboxrecomp`: MIT, **except** its Xbox audio and graphics components in `src/apu/` and
  `src/nv2a/`, which come from [xemu](https://github.com/xemu-project/xemu) and are
  **LGPL-2.1-or-later**. See its [LICENSE](third_party/xboxrecomp/LICENSE),
  [NOTICE](third_party/xboxrecomp/NOTICE) and [LICENSES](third_party/xboxrecomp/LICENSES). Their
  source, with every change made to it, is in this repository, and a release carries these texts in
  `licenses/`.
- [SDL3](https://github.com/libsdl-org/SDL) and [SDL3_net](https://github.com/libsdl-org/SDL_net): zlib.

Not affiliated with or endorsed by Electronic Arts, Microsoft, Sony, Tiger Woods or the PGA TOUR. All
trademarks belong to their owners.
