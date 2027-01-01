# rePOP for Nintendo Switch

**Prince of Persia: The Sands of Time (Xbox), running natively on the Nintendo Switch.**

**[Open the web installer](https://barelyagamer.github.io/rePOP-Switch/)** &nbsp;|&nbsp; **[Download the latest version](../../releases/latest)**

rePOP is an **unofficial** Switch port of [reSOT](https://github.com/FulGerNet/rePOP), a static
recompilation of the original Xbox game to native code. It is not made by or affiliated with the
reSOT authors; please report Switch problems here, not to reSOT. The game's own code runs as a native Switch program
(`rePOP.nro`), with the Xbox hardware replaced by software and the graphics drawn with the Switch's
own GPU.

> **The game is not included.** You need your own copy of the original **Xbox** game (USA/NTSC
> disc). This repository and its releases contain no game files.

---

## What you need

- A Nintendo Switch (any model, including the Lite) running custom firmware (Atmosphère) with
  the Homebrew Menu.
- Your own **Prince of Persia: The Sands of Time** disc for the **original Xbox**, **USA / NTSC**
  version, as a disc image (`.iso`). Both an XISO (about 2.3 GB) and a full redump image (about
  7 GB) work.
- About **8 GB free** on the SD card: about 2.3 GB for the game files, plus about 5 GB that the
  game uses for its Xbox hard-disk images and saves.
- About 5 GB free on your computer while you install (the zip, and the folder you unzip from it).

## Installing

### With the web installer (easiest)

1. Open the **[web installer](https://barelyagamer.github.io/rePOP-Switch/)** in your browser.
2. Pick your own disc image and press **Create zip**. Everything happens on your own computer:
   nothing is uploaded.
3. Unzip `SandsOfTime-switch.zip` and copy its `switch` folder to the root of your SD card. If your
   computer asks, choose **Merge**, not Replace: Replace would delete your other homebrew and your
   saves.
4. Start it in title mode, as in step 3 below.

**Updating from an older version?** Only replace `SD:/switch/rePOP/rePOP.nro` with the one from the
[latest release](../../releases/latest). Your saves and settings stay as they are.

### By hand

1. **Download `rePOP.nro`** from the [Releases](../../releases) page and copy it to
   `SD:/switch/rePOP/rePOP.nro`.

2. **Copy your game files** to `SD:/switch/rePOP/game/`.
   Extract your disc image (`.iso` / `.xiso`) with a tool such as
   [extract-xiso](https://github.com/XboxDev/extract-xiso), then copy **everything** from it into
   the `game` folder. It should look like this:

   ```
   SD:/switch/rePOP/
   ├── rePOP.nro
   └── game/
       ├── default.xbe
       ├── prince.bf
       ├── shaders.bin
       ├── dashupdate.xbe
       ├── update.xbe
       ├── MEDIA/
       ├── POP1/
       ├── POP2/
       ├── SOUND/
       └── VIDEO/
   ```

   Only the USA retail `default.xbe` is accepted. Its SHA-256 is
   `753C58B191279BF4D1A8B28A936DF36AA222ED566487AB1FBDFCD090E91EE379`. If the game refuses yours,
   use the web installer: it also handles full disc images, where this file differs slightly.

3. **Start it in title mode (full memory).** Hold **R** while you start any installed game, so the
   Homebrew Menu opens with full memory, then choose **rePOP**. Started from the album (applet
   mode), it stops with a message: applet mode does not have enough memory.

The first start shows "Preparing shaders for smooth play" and can take a few minutes. It happens
once (B skips it; the rest is then prepared on the next start). Shaders are cached in
`SD:/switch/rePOP/shadercache/`, so keep that folder when you update.

## Controls

The buttons follow their **position** on an Xbox controller:

| Switch | Action |
| --- | --- |
| B (bottom) | Jump / confirm |
| A (right) | Cancel / drop down / back |
| Y (left) | Sword |
| X (top) | Dagger |
| ZL | Left trigger (rewind time) |
| ZR | Right trigger (special actions) |
| L | Alternate view of the area |
| R | First-person look |
| + | Start (pause) |
| − | Back |
| − and + together | **rePOP settings menu** |

## Settings menu (− and + together)

| Setting | Choices |
| --- | --- |
| FPS counter | On / Off |
| Frame cap | 30 / 60 FPS |
| Resolution | 480p / 540p / 720p (default) |
| Infinite health | On / Off |
| Infinite sand | On / Off |

Up/Down picks a row, A (or Left/Right) changes it, and B closes the menu. While it is open the
game keeps running but ignores your buttons, so open it from the pause menu during fights. Settings are saved in `SD:/switch/rePOP/resot-options.ini`.

The resolution adjusts automatically: when a scene gets too heavy, the picture steps down a little
for a moment.

## Saves

Saves are kept in `SD:/switch/rePOP/saves/`. Back up that folder before replacing the SD card or
deleting the game.

## Known issues

- The game aims for 60 FPS. Short pauses while a new area loads are still possible.
- Infinite health keeps your health bar full, but falls the game treats as fatal still end your life.
- Some lighting may look different from the original in places.

## Changes

**v2**
- Much faster: the port now uses the engine of the
  [The Two Thrones port](https://github.com/barelyagamer/reT2T-Switch).
- Far fewer stutters: the game no longer pauses to build effects while you play.
- 720p is now the default resolution. If you update from v1.x with 480p saved, it changes to 720p
  once; you can pick 480p again in the settings menu.
- Saving at a fountain no longer stops the picture for a moment.
- Fixed a rare freeze after loading or going back to the menu.
- Fixed the thin bright line at the top and left of the pause screen.
- Fixed two calculation mistakes that could affect swinging parts, look angles and some far-away
  sounds.

**v1.2**
- Shaders are now prepared once on the first start, to cut the stutters the first time something
  new appears.
- Fixed the sound sometimes cutting out for good, and the freeze that could follow it.

**v1.1**
- Fixed scenery and the Prince vanishing for a moment in busy areas (for example the tower and
  statue rooms after the hourglass), often with the game slowing to a crawl for a few seconds.
  The game was reusing graphics memory before the Switch had finished drawing from it.
- Fixed glowing light halos breaking the picture on some playthroughs (their results were written
  over drawing commands).
- Fixed a rare timing mix-up that could skip a batch of drawing commands.

**v1.0**: first release.

## Source code and building

The full source of the Switch port is in this repository, on top of reSOT's source:
`port/switch/` is the Switch host (deko3d renderer, input, audio, settings menu, boot splash),
and the Switch changes to the shared runtime are marked `RE-SoT` in `port/third_party/xboxrecomp/`.
[README-reSOT.md](README-reSOT.md) is reSOT's own README.

Not in this repository: the game, and the C code reSOT lifts from the game's executable
(`source/xbox-retail/gen/`). Take that folder from [reSOT](https://github.com/FulGerNet/rePOP)
or regenerate it from your own `default.xbe` with reSOT's `tools/recomp.ps1`.

To build `rePOP.nro` (macOS or Linux):

1. Install [devkitPro](https://devkitpro.org/wiki/Getting_Started) with `switch-dev` and
   `switch-zlib`, plus CMake, Ninja and ccache.
2. Clone [street2-nx](https://github.com/xsaja/street2-nx) **beside** this repository as
   `switch-reference` (the build uses its `third_party/`: SDL3 headers, SPIRV-Cross, glslang, uam).
3. Put `source/xbox-retail/gen/` in place (above).
4. Run `port/switch/build.sh`. The NRO is `build-switch/rePOP.nro`.

The release build also uses profile data from play sessions (PGO, `-DRESOT_PGO=use`), which is
not published; without it the build is the same code, a little slower.

## Credits and licences

See [NOTICE.md](NOTICE.md) for the full list.

- **reSOT** by FulGerNet / theLlamaNet: the recompilation, Xbox runtime, Windows and Android ports.
  MIT licence for reSOT's own code.
- **xboxrecomp** (MIT), with parts derived from **xemu** (LGPL-2.1-or-later).
- The Switch host borrows its approach and small pieces from
  [**street2-nx**](https://github.com/xsaja/street2-nx) by xsaja (GPL-3.0).
- The [web installer](https://barelyagamer.github.io/rePOP-Switch/) (branch `gh-pages`) is modelled on
  [nfsmw-nx-installer](https://github.com/StevensND/nfsmw-nx-installer) by StevensND.
- Performance ideas from [**brextreme-nx**](https://github.com/xsaja/brextreme-nx) by xsaja
  (studied as a reference; no code used).
- The PGO speed-up (profile-guided optimisation) and LTO setup follow
  [**renut_nx_ultimate_base**](https://github.com/ChanseyIsTheBest/renut_nx_ultimate_base) by
  ChanseyIsTheBest (GPL-3.0): `port/switch/src/pgo_switch.c` is adapted from its `banjo_pgo.cpp`
  (from [sa2-nx](https://github.com/ChanseyIsTheBest/sa2-nx)), and `port/switch/tools/pgo_merge.py`
  from its `pgo_merge.py` and `pgo_summary.py`. The method comes from
  [nfsmw-nx](https://github.com/StevensND/nfsmw-nx) by StevensND. The memory look-ahead also follows
  renut_nx_ultimate_base.
- [**NX Controller Integration Guide**](https://github.com/JohnJames29/NX-Controller-Integration-Guide)
  by JohnJames29 and contributors: the reference for showing the Switch controller on the Controls
  page (no code or pictures copied).
- **libnx** and **deko3d** (devkitPro), **SPIRV-Cross**, **glslang**, **SDL3** headers.
- **zlib** (boot splash).
- Prince of Persia: The Sands of Time is © Ubisoft. This project is not affiliated with or
  endorsed by Ubisoft or Nintendo.

The Switch port's code is licensed under the GNU General Public License version 3
([LICENSE](LICENSE)), as street2-nx's is. reSOT's own code stays under its MIT licence
([LICENSE-reSOT.txt](LICENSE-reSOT.txt)). Every licence is in [LICENSES.txt](LICENSES.txt).
This repository and its releases contain no game files.
