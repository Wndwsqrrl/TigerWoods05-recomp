# Tiger Woods PGA TOUR 2005 - PC Port

A native Windows and Linux port of the Original Xbox version of *Tiger Woods PGA TOUR 2005*, made by
static recompilation: the game's code runs as a normal 64-bit program, not in an emulator.

**You need your own copy of the game.** No game files are included here or in the releases, and none
will be provided: you supply the files from your own Original Xbox disc.

## Features

- True 16:9 widescreen, 480p to 4K internal resolution, up to 16x anisotropic filtering
- 60 FPS, with presets for slower and faster PCs
- **PC SETTINGS** in the game's own Options menu; changes apply at once
- Xbox, PlayStation and other controllers, with button prompts that follow the controller in use
- Imports PlayStation 2 and Original Xbox saves
- Loose-file and texture mods

## What you need

| | |
|---|---|
| Game | Your own *Tiger Woods PGA TOUR 2005* for the Original Xbox, **North American (NTSC-U)** disc. Other regions do not work |
| System | Windows 10 or 11 (64-bit), or 64-bit Linux with glibc 2.38 or newer (Ubuntu 24.04, Fedora 39, ...) |
| Graphics | OpenGL 3.3 |
| Disk | About 3 GB. Use an NTFS drive on Windows: on exFAT or FAT the save folder needs 5 GB more |
| Controller | Recommended. A keyboard works too |

## Setup

1. Download the release for your system and unpack it into a folder of its own.
2. Dump your Original Xbox disc to an `.iso`, and unpack the image with an Xbox ISO tool such as
   [extract-xiso](https://github.com/XboxDev/extract-xiso). Full disc images and trimmed ones
   (`.xiso`, `.xiso.iso`) both work; the PS2 disc does not.
3. Put the disc's files in a folder named `game_data` next to the program, so that `default.xbe` is
   directly inside it:

   ```
   TigerWoods05/
     tw2005.exe          (tw2005 on Linux)
     game_data/
       default.xbe
       Data/
       ...
   ```

4. Run `tw2005.exe` (on Linux, `./tw2005`).

With [RecompLauncher](https://recomplauncher.com), add the folder and pick your `.iso`, `.xiso`
or extracted folder when it asks. It unpacks the image for you; `recomplauncher.json` tells it the
rest.

Saves are kept in `saves/`. SDL3 is built into the program, so there is nothing else to install.

### Android

For 64-bit ARM devices with Android 10 or newer and about 3 GB free. There is no ready-made APK yet;
build it with `android/gradlew -p android assembleDebug` (needs the Android SDK and NDK).

1. Put your `.iso` or `.xiso` on the device.
2. Open the app, tap **Choose disc image** and pick it. It is unpacked once, then the game starts.
3. You can delete the image afterwards.

If it is interrupted, choose the same image again and it carries on. Uninstalling the app deletes the
game's files and your saves.

### Settings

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

### Controls

Controllers work as on the Xbox, with **Black** on RB / R1 and **White** on LB / L1. Keyboard:

| Key | Button | Key | Button |
|---|---|---|---|
| Arrows | D-pad | Q / E | White / Black |
| W A S D | Left stick (swing) | 1 / 3 | Left / right trigger |
| I J K L | Right stick | Enter | Start |
| Z X C V | A B X Y | Backspace | Back |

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

- Online play does not work. EA's servers for the game are gone.
- Rarely, the game stops while starting. Close it and start it again.
- On Windows the game writes `tw2005.log` next to itself. Attach it when you report a problem.

## Building

The game's code is not in this repository: it is generated from your own `default.xbe` by the
[xboxrecomp](https://github.com/sp00nznet/xboxrecomp) lifter into `recomp_gen/`. Building also needs
CMake 3.20, a C++20 compiler (Visual Studio 2022, GCC 13), and the SDL3 and SDL3_net sources in a
folder named by `TW05_MLB_ROOT`:

```
cmake -S . -B build/win -DTW05_MLB_ROOT=<folder with third_party/SDL and third_party/SDL_net>
cmake --build build/win --config Release --target tw2005
python scripts/package_release.py
```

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
