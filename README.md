# rePOP for Nintendo Switch

**Prince of Persia: The Sands of Time (Xbox), running natively on the Nintendo Switch.**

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
- Your own **Prince of Persia: The Sands of Time** Xbox disc, **USA / NTSC** version, dumped to
  files (see step 2).
- About **8 GB free** on the SD card: about 2.3 GB for the game files, plus about 5 GB that the
  game uses for its Xbox hard-disk images and saves.

## Installing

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
   `753C58B191279BF4D1A8B28A936DF36AA222ED566487AB1FBDFCD090E91EE379`.

3. **Start it in title mode (full memory).** Hold **R** while you start any installed game, so the
   Homebrew Menu opens with full memory, then choose **rePOP**. Started from the album (applet
   mode), it stops with a message: applet mode does not have enough memory.

The first start takes longer while shaders are compiled. They are cached in
`SD:/switch/rePOP/shadercache/`, so later starts are faster.

## Controls

The buttons follow their **position** on an Xbox controller:

| Switch | Action |
| --- | --- |
| B (bottom) | Jump / confirm |
| A (right) | Roll / drop / back |
| Y (left) | Sword |
| X (top) | Dagger |
| ZL | Left trigger (rewind time) |
| ZR | Right trigger (special actions) |
| L / R | First-person look / alternate camera |
| + | Start (pause) |
| − | Back |
| − and + together | **rePOP settings menu** |

## Settings menu (− and + together)

| Setting | Choices |
| --- | --- |
| FPS counter | On / Off |
| Frame cap | 30 / 60 FPS |
| Resolution | 480p (default) / 540p / 720p |
| Infinite health | On / Off |

Up/Down picks a row, A (or Left/Right) changes it, and B closes the menu. While it is open the
game keeps running but ignores your buttons, so open it from the pause menu during fights. Settings are saved in `SD:/switch/rePOP/resot-options.ini`.

The resolution adjusts automatically when a scene is heavy, so 540p/720p are sharper in light
scenes and step down in big fights.

## Saves

Saves are kept in `SD:/switch/rePOP/saves/`. Back up that folder before replacing the SD card or
deleting the game.

## Known issues

- The frame rate is 60 FPS most of the time and can dip to about 47–50 in large fights.
- Infinite health keeps your health bar full, but falls the game treats as fatal still end your life.
- Some lighting may look different from the original in places.

## Credits and licences

See [NOTICE.md](NOTICE.md) for the full list.

- **reSOT** by FulGerNet / theLlamaNet: the recompilation, Xbox runtime, Windows and Android ports.
  MIT licence for reSOT's own code.
- **xboxrecomp** (MIT), with parts derived from **xemu** (LGPL-2.1-or-later).
- The Switch host borrows its approach and small pieces from
  [**street2-nx**](https://github.com/xsaja/street2-nx) by xsaja (GPL-3.0).
- Performance ideas from [**brextreme-nx**](https://github.com/xsaja/brextreme-nx) by xsaja
  (studied as a reference; no code used).
- **libnx** and **deko3d** (devkitPro), **SPIRV-Cross**, **glslang**, **SDL3** headers.
- Prince of Persia: The Sands of Time is © Ubisoft. This project is not affiliated with or
  endorsed by Ubisoft or Nintendo.
