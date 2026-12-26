# The Sands of Time (rePOP) web installer

A page that turns the player's own *Prince of Persia: The Sands of Time* (original Xbox, USA)
disc image into one zip for the Nintendo Switch SD card, in the browser. Modelled on
[nfsmw-nx-installer](https://github.com/StevensND/nfsmw-nx-installer) by StevensND.

What it does:

1. Reads the disc image (`.iso`: XISO, or a full redump image) with a small XDVDFS reader
   (`lib/xdvdfs.js`). Nothing is uploaded.
2. Checks `default.xbe` against the supported retail build (SHA-256). The port knows the game by the
   file the usual XISO tools produce, which has one byte changed (the disc media check). For a dump
   with the file as pressed, the installer changes that byte too, and then checks the SHA-256.
3. Writes `SandsOfTime-switch.zip` (`lib/zip.js`, stored, ZIP64 when needed):
   - `switch/rePOP/rePOP.nro`: the released port (`payload/`, SHA-256 checked)
   - `switch/rePOP/game/`: every file from the player's disc
4. Saves with the File System Access API (Chrome, Edge) or a service-worker download
   (`sw.js`: Firefox, Safari).

No game files are on the site or in this repository. The Switch prepares the shaders itself on
the first start. This branch (`gh-pages`) is the site itself; the source of the port and all
credits are on the [`main`](../../tree/main) branch.

## Look

`style.css`, with the game's cover in `art/`. The cover artwork and logo are © Ubisoft
Entertainment and are not covered by this repository's licence.

## A new release

Use the exact `rePOP.nro` of the GitHub release:

```
python3 tools/make-payload.py --nro <rePOP.nro> --version <v>
```

## Testing

`node tests/node-test.mjs <image.iso> <out.zip>` builds the game part of the zip without a
browser. Locally: `python3 -m http.server 8766 --bind 127.0.0.1` in this folder.
