# undertale-ds

A Nintendo DS runtime for GameMaker Studio 1.4 games, built to play **your own copy of
Undertale** on a DS flashcart (tested with an R4).

It is not a remake. The repository holds no game code, art, text or music. A converter
reads the `data.win` from your own installation, and a small virtual machine on the DS
runs the game's original compiled scripts from that file. The game behaves the way the
original does because it *is* the original logic.

> Personal project. To use it you need a legitimately owned copy of the game. Never
> commit or share the converted data (`out/`, `.gitignore` already excludes it).

## Status

| Area | State |
| --- | --- |
| Scope | The Ruins (start of the game to the end of the Ruins) |
| Overworld | Plays at 30 fps on the top screen; 1:1 pixels, cropped to the DS screen around the player and any text box |
| Battles | Split across both screens: enemies and speech bubbles on top, the bullet box, soul, HP and buttons on the bottom |
| Menus | The `C` menu (items/stats/phone) is shown on the bottom screen while the game stays on top |
| Dialogue | Typed text at full speed (unchanged text boxes are re-used instead of redrawn) |
| Audio | Music and sound effects through a software mixer |
| Saves | Written to the SD card in `/undertale/save/` |

Known issues being worked on: enemy names missing in some battle menus, some battle
slowdown, and the camera crop occasionally framing a scene oddly.

## Controls

| DS | Game |
| --- | --- |
| D-pad | Move / select |
| A | Confirm (`Z`) |
| B | Cancel / run (`X`) |
| X, Y or Start | Menu (`C`) |
| Select (hold) | Performance overlay |

## How it works

```
data.win ──tools/convert.py──▶ out/ut/*  (copy to SD: /undertale/data)
                                   │
                     DS ROM (src/*.c) loads it and interprets the bytecode
```

* **`tools/`** (Python)
  * `gmdata.py`: reader for GameMaker 1.4 (bytecode 16) `data.win` chunks.
  * `gmcode.py`: bytecode disassembler, also handy for debugging scripts.
  * `convert.py`: turns sprites, backgrounds, fonts, rooms, objects, code and audio into compact
    files the DS can load or stream from SD.
* **`src/`** (C, shared by the DS and PC builds)
  * `vm.c`: stack-based interpreter for GML bytecode, with precomputed variable slots
    and hot paths placed in ITCM on the DS.
  * `value.c`, `data.c`: values, strings and arrays (reference counted), and the loader for the converted data.
  * `world.c`: instances, events, alarms, collisions, paths, rooms, views, and the
    split-screen battle layout.
  * `builtins.c`: the GML built-in functions the game uses (drawing, strings, ini files,
    audio, …).
  * `draw.c`: drawing commands and text layout (a software rasterizer on the PC).
  * `gpu.c`: DS renderer that turns the game's drawing into DS 3D polygons, with a texture cache
    in VRAM, 64-pixel tiling for large images and a per-instance draw cache.
  * `nds.c`: DS platform layer: dual-screen display capture, input, audio mixer, SD access.
  * `host.c`: PC build (SDL2) used for testing: headless runs, scripted input,
    screenshots, an interactive control mode and a bytecode profiler.
* **`tests/`**: input routes and helper scripts that replay a play-through on the PC build.

### Rendering on two screens

The game draws a 640×480 view. On the DS each frame is drawn by the 3D engine, then
captured into VRAM and shown on the second screen while the next picture is drawn. That
puts two different 256×192 pictures on screen at 30 fps. Where the split falls during
battles comes from the game's own layout data: everything below the dialogue/bullet box
goes on the touch screen.

## Building

### Requirements

* Your own Undertale installation (the folder containing `data.win`)
* Python 3
* [devkitPro](https://devkitpro.org/) devkitARM with libnds, or Docker with the
  `devkitpro/devkitarm` image
* For the PC test build: gcc and SDL2

### 1. Convert your game data

```sh
python3 tools/convert.py ~/path/to/Undertale out/ut
```

### 2. Build the DS ROM

```sh
docker run --rm -u $(id -u):$(id -g) -v $PWD:/p -w /p/nds devkitpro/devkitarm make
# result: nds/nds.nds
```

### 3. Put it on the SD card

```
/UNDERTALE.nds            ← nds/nds.nds
/undertale/data/...       ← contents of out/ut
/undertale/save/          ← created automatically
```

### PC test build (optional)

```sh
make -f Makefile.host
./build/ut_host out/ut                      # window
./build/ut_host out/ut -headless -frames 4700 -input tests/route_dodge2.txt
./build/ut_host out/ut -ctl                 # drive it from stdin: "f N BUTTONS", "shot FILE", "dump", "prof N B"
```

`tests/mkin.py` writes input routes: `mkin.py START "[(BTN,count,hold,gap),...]"`.

## Performance notes

The DS has a 67 MHz ARM9 with no floating-point unit and 4 MB of RAM, and the game's
scripts were written for a PC. Things that made the biggest difference:

* hardware 3D instead of a software framebuffer
* caching string hashes and lookups, interning one-character strings
* skipping trigonometry for the common zero-angle and straight-direction cases
* re-using the previous frame's polygons for text boxes whose state has not changed
* keeping the interpreter's hottest functions in ITCM

Hold **Select** in game for an overlay showing logic, draw, audio and GPU time per frame, fps,
texture uploads and free VRAM.
