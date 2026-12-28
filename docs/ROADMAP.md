# Known issues and plans

What is wrong today, what has not been tested enough, and what may come next. Plans are intentions, not
promises, and there are no dates.

Last updated for **v1.1.0**.

- [Where things stand](#where-things-stand)
- [New in v1.1.0](#new-in-v110)
- [Known issues](#known-issues)
- [Not tested enough](#not-tested-enough)
- [Plans](#plans)
- [Not planned](#not-planned)
- [How to help](#how-to-help)

## Where things stand

| Area | Windows | Linux | Android |
|---|---|---|---|
| Menus, rounds, saves | Works; a full 18 holes has been played | Works | Works; no full round confirmed yet |
| Speed on the course | About 60 FPS at 1080p on a recent laptop | Not measured on an ordinary Linux PC | About 53 to 60 FPS at the tee on the one tablet tested |
| 16:9 widescreen | Works; some screens may be out of place | Same | Same |
| 21:9 on the course | Works | Works under WSL | Not tried |
| Controllers | Works | Not tried with a real controller | Works with a DualSense; touch controls too |
| Set up from a disc image | Works | Works by naming the image; file window not tried | Works |
| PS2 / Xbox save import | Works | Works | Not in the app |
| Online play | No | No | No |

## New in v1.1.0

- **21:9 ON COURSE**, a third **ASPECT RATIO** choice: the course fills a 21:9 screen and the menus stay 16:9
- Fixed: a mod texture could draw black, such as the beach on the first hole at Greek Isles
- Fixed: the rows of the Trophy Room's Par 5 Eagles list stuck out to the left in 16:9
- Real Time Events work again: the disc's calendar stopped at 2007, and later years' dates are now worked out
  (moon phases, eclipses, Easter and the other holidays)

## Known issues

### Starting up

- **The game can stop while starting.** Rarely, it freezes on the title or copyright screen. In testing it
  happened once in roughly 80 starts, and the cause is not known. Close it and start it again; saves are
  not affected. If it happens to you often, please [report it](#how-to-help): that would help to find it.

### Picture

- **Menus, text and graphics can be out of place in 16:9.** The game was drawn for 4:3, and this port moves
  each piece of a screen to fit the wider picture. Many screens have been fixed, but there are a lot of
  them and some have surely been missed. You may see:
  - text that is off-centre, or outside its box
  - panels, bars or tabs that come apart, overlap or stop short of the edge
  - on the course, a label, icon or panel in the wrong place, or one that jumps

  **To get around it**, set **ASPECT RATIO** to 4:3 in PC SETTINGS, or pick the **XBOX / PS2** preset. Please send
  a [screenshot](#how-to-help) and say which screen it is: each one has to be found and fixed by itself.
- **The HUD in 21:9** sits at the edges of the wide picture, not in the middle 16:9 area.
- **Text over the money breakdown in 4:3.** Between the scorecard and the money breakdown, the game draws one
  frame with the text of both. That frame is skipped in 16:9 but may still show in 4:3.
- **Flash when leaving the attract demo.** If you leave the demo that plays at the title screen, a blue or
  broken frame may show before the menu. The game reuses the course's memory while its last frame is
  still being drawn. It did not appear in the latest tests, but the cause is still there: the one certain
  fix cost about a quarter of the speed on the course.
- **Rings flicker on the online loading screens.** The background circles can jump or change size there.
- **Wrong colours, seen once.** One screen came up in red and green and could not be made to do it again.
- **Objects at the edge in 16:9.** The game was made for 4:3 and skips what it thinks is out of view. That
  view was widened, but a tree or rock may still pop in at the sides while you aim.
- **The course editor's button prompts take two rows.** That is the game's own layout.

### Speed

- **4K does not hold 60 FPS** on a laptop RTX 4050; it was about 36 at the tee when last measured. That is why
  no preset uses it.
- **Very weak PCs dip.** Held to two processor threads at 480p, the game averaged above 60 FPS but fell to 33
  in places. Use the **LOW END PC** preset.

### Controls

- **The loading screen with the whole controller** always shows the default buttons, also after you change
  them.
- **Keyboard keys cannot be changed inside the game**, only in RecompLauncher or `tw2005.env`.
- **L3 and R3 have no row of their own** on the CONTROLLER page. RecompLauncher and `tw2005.env` have them.

### Saves

- **Importing needs Python** and is done outside the game.
- **A round suspended on the PS2 is not carried over.** The rest of the profile is.
- **On exFAT and FAT drives the save folder needs about 5 GB.** NTFS does not have this problem.

### Android

- **Touch buttons can cover parts of the menus.**
- **Short dips.** The lowest seen was 20 FPS for a moment at 1080p. **LOW END PC** was steadier.
- **Uninstalling deletes your saves**, and the app has no backup of its own yet.

### Online

- **Play Online cannot reach a match.** EA's servers closed long ago. See [Online play](#online-play).

## Not tested enough

These may work perfectly. Nobody has checked them well enough to say so.

- **Every screen in 16:9.** The less visited ones above all: tournaments, records, medals, the course
  editor and the messages that pop up during a round.
- **Full rounds on every course**, and long sessions. One full round at Pebble Beach has been confirmed.
- **Several players on one machine**, with one controller each or passing one around.
- **Linux on a real machine.** It was tested under Windows' Linux layer (WSL) only.
- **Graphics cards** other than NVIDIA RTX 4050 and recent Intel. One player reports good results
  on an AMD RX 9060 XT; no other AMD card is known to have been tried.
- **Old PCs.** The weak PC above was a fast one held back.
- **Android devices** other than a Galaxy Tab S8+, and v1.1.0 on any device.
- **Finishing a Real Time Event.** Events start; saving the reward, and how a completed event shows the next
  year, have not been checked.
- **Remapped buttons on a real controller.** They were tested with a simulated one.
- **Action Replay MAX (`.max`) and CodeBreaker (`.cbs`) saves.** The importer reads them, but there was no real
  file to try.

## Plans

### Next: stability

The base game comes first.

1. Find the freeze while starting.
2. Remove the demo flash without losing speed.
3. Go through every menu and course screen in 16:9 and fix text and panels that are out of place.
4. Fix the flickering rings.
5. Play full rounds on every course and fix what turns up.
6. Act on players' reports.

### Comfort

- More settings: vibration strength, swing stick sensitivity, volume, and silence when the window is not in
  front
- An FPS counter in the picture, since fullscreen has no title bar
- Keyboard keys in the game's own settings
- PlayStation button pictures without a PS2 disc. The Xbox disc turns out to contain a set, except for the
  loading screen

### Android

- Keep the touch buttons clear of the menus
- Back up and restore saves from the app
- Import PS2 and Xbox saves in the app
- Test on more devices, with other graphics chips

### Linux

- Test and tune on ordinary Linux PCs and handhelds, with real controllers

### Online play

**Parked, not cancelled.** The aim is to play against each other without EA's servers. How far it got:

| Step | State |
|---|---|
| Sign in without Xbox Live | Done |
| Reach the online menu through a stand-in for EA's server | Done |
| Rooms, creating a game, joining it | Done |
| Two copies of the game connect directly | Done |
| Set up the match | **Stuck here**: both sides wait at "Joining game" |
| Load the course together and keep every shot in step | Not started |
| Quick Play | Does nothing yet |

It is off by default and only of use to developers. What is known about the protocol is in
[phase5_ea_online.md](phase5_ea_online.md). Each of the remaining steps could hold surprises, so there is no
estimate.

### Maybe later

- A smaller install that leaves out the movies and files the game does not need (about 0.7 GB)
- 4K at 60 FPS
- Guides and tools for mods: textures, courses, golfers and music

## Not planned

- **Game files.** They will never be included, linked or provided. You need your own disc.
- **The PlayStation 2 disc as a source.** This port is made from the Xbox version's code, which the PS2 disc
  does not have. PS2 *saves* can be imported.
- **Other regions**, for now. The port is made from the North American disc, and another release's code
  differs.

## How to help

**Report a problem** in the [issues](https://github.com/Wndwsqrrl/TigerWoods05-recomp/issues), with:

- the version, and your system, processor and graphics card
- what you did, what happened, and whether it happens every time
- a screenshot, if it is something you see, and whether it also happens in 4:3
- on Windows, `tw2005.log` from the program's folder, copied **before** you start the game again

Never attach game files or a disc image.

**Test something** from [Not tested enough](#not-tested-enough) and say how it went. "It works" is useful too,
above all for AMD graphics, real Linux PCs, other Android devices and full rounds.
