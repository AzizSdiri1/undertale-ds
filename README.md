# undertale-ds

A Nintendo DS runtime for GameMaker Studio 1.4 games, built to play **your own copy of
Undertale** on a DS flashcart (tested with an R4).

It is not a remake. The repository holds no game code, art, text or music. A converter
reads the `data.win` from your own installation, and a small virtual machine on the DS
runs the game's original compiled scripts from that file. The game behaves the way the
original does because it *is* the original logic.

> To use it you need a legitimately owned copy of the game. Never
> commit or share the converted data (`out/`, `.gitignore` already excludes it).

## Status

| Area | State |
| --- | --- |
| Scope | The Ruins (start of the game to the end of the Ruins) |
| Overworld | 30 fps across both screens at 1:1 pixels: the game's view runs down from the top screen, with more of the room below it where the room is taller |
| Battles | Split across both screens: enemies and speech bubbles on top, the bullet box, soul, HP and buttons on the bottom, all at 1:1 pixels |
| Menus | The `C` menu (items/stats/phone) is shown on the bottom screen |
| Dialogue | Text boxes always at the bottom of the bottom screen; typed text at full speed (unchanged text boxes are re-used instead of redrawn) |
| Audio | Music and sound effects through a software mixer |
| Saves | Written to the SD card in `/undertale/save/` |

Tested through the Ruins' first rooms, the rock puzzle and the spike walk with Toriel (mostly in
melonDS); later rooms may still have rough edges.

## Controls

| DS | Game |
| --- | --- |
| D-pad | Move / select |
| A | Confirm (`Z`) |
| B | Cancel / run (`X`) |
| X, Y or Start | Menu (`C`) |

## How it works

```
data.win ──tools/convert.py──▶ out/ut/*  (copy to SD: /undertale/data)
                                   │
                                   ├──tools/aot.py──▶ build/aot_ds/*.c  (hot game scripts as C)
                                   │
                     DS ROM (src/*.c + build/aot_ds) loads the data, runs the compiled
                     scripts natively and interprets the rest of the bytecode
```

* **`tools/`** (Python)
  * `gmdata.py`: reader for GameMaker 1.4 (bytecode 16) `data.win` chunks.
  * `gmcode.py`: bytecode disassembler, also handy for debugging scripts.
  * `convert.py`: turns sprites, backgrounds, fonts, rooms, objects, code and audio into compact
    files the DS can load or stream from SD.
  * `aot.py`: ahead-of-time compiler from the converted bytecode to C. Each code entry becomes
    a C function that behaves exactly like the interpreter running it (same rounding, string and
    reference-count rules), with the VM stack turned into C variables and numbers kept as plain
    doubles where the compiler can prove they are numbers. `--profile`/`--budget` pick the
    entries worth the RAM on the DS.
* **`src/`** (C, shared by the DS and PC builds)
  * `vm.c`: stack-based interpreter for GML bytecode, with precomputed variable slots
    and hot paths placed in ITCM on the DS. Hands code entries over to the compiled versions
    when a matching `build/aot*` table is linked in (`aot.h` is the support code they use).
  * `value.c`, `data.c`: values, strings and arrays (reference counted), and the loader for the converted data.
  * `world.c`: instances, events, alarms, collisions (including GameMaker's handling of solid
    instances, which pushable rocks rely on), paths, rooms, views, and the screen layout.
  * `builtins.c`: the GML built-in functions the game uses (drawing, strings, ini files,
    audio, …).
  * `draw.c`: drawing commands and text layout (a software rasterizer on the PC).
  * `gpu.c`: DS renderer that turns the game's drawing into DS 3D polygons, with a texture cache
    in VRAM, 64-pixel tiling for large images and a per-instance draw cache.
  * `nds.c`: DS platform layer: dual-screen display (driven from the vblank interrupt), input,
    audio mixer, SD access.
  * `host.c`: PC build (SDL2) used for testing: headless runs, scripted input,
    screenshots, an interactive control mode and a bytecode profiler.
* **`tests/`**: input routes and helper scripts that replay a play-through on the PC build.

### Rendering on two screens

The DS's 3D engine draws one 256×192 picture per screen refresh. The vblank interrupt
alternates between the screens: the picture for one is drawn live and captured into VRAM, and
the other screen shows its last captured picture, so both run at 30 fps. The interrupt always
sends the last frame the game finished, so the screens keep their rate even when a game frame
takes longer than one refresh (the game still runs at most 30 frames a second, like the original).

Everything the game draws in a frame is recorded once (`gpu.c`) and placed per screen:

* **Overworld:** the game's 320×240 view at 1:1 pixels. The two screens are one 256×384 window:
  it starts at the view's top row when the whole room fits in 384 rows, else it keeps the view's
  middle in the lower half of the top screen and shows the room below it on the bottom screen.
  Horizontally it follows the player. The text box (its frame, text and the face beside it) is
  drawn separately at the bottom of the bottom screen, keeping all of its text in view; the `C`
  menu goes to the bottom screen as well.
* **Battles:** the game draws a 640×480 view, shown at half size. Where the split falls comes from
  the game's own layout data: everything below the top of the dialogue/bullet box goes on the
  bottom screen, at 1:1 pixels. That screen is 32 pixels narrower than the battle, so its three
  bands are placed separately: the box's text keeps its pixels and moves as one block while the
  box frame (plain colour) is narrowed to the screen when it is wider; the HP line is shown
  through its own window; and the gaps between FIGHT, ACT, ITEM and MERCY are closed up so all
  four buttons fit without being scaled.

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

### 2. Compile the game's hot scripts to C (optional, much faster)

The DS only has room for part of the game as native code, so first measure which scripts
run the most with the PC test build, then compile those:

```sh
make -f Makefile.host AOT=none          # interpreter-only PC build
for r in dodge2 dummy froggit menu; do
  UT_SELFPROF=build/selfprof.txt ./build/ut_host out/ut -headless -frames 7000 -input tests/route_$r.txt
done
python3 tools/aot.py out/ut build/aot_ds --profile build/selfprof.txt --budget 90000 --chunk 40
```

`--budget` is in bytes of bytecode (about 4 bytes of Thumb code each); 90000 covers 99.3% of
what the test routes run in about 380 KB. Everything else is interpreted as before. The
generated code comes from your copy of the game: it stays in `build/` and must not be shared.
Without `build/aot_ds` the ROM simply interprets everything.

### 3. Build the DS ROM

```sh
docker run --rm -u $(id -u):$(id -g) -v $PWD:/p -w /p/nds devkitpro/devkitarm make
# result: nds/nds.nds
```

### 4. Put it on the SD card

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
./build/ut_host out/ut -ctl                 # drive it from stdin: "f N BUTTONS", "shot FILE", "dump", "prof N B",
                                            # "goto ROOM", "gset NAME VALUE", "create OBJECT [X Y]", "pos OBJECT X Y"
```

`tests/mkin.py` writes input routes: `mkin.py START "[(BTN,count,hold,gap),...]"`;
`tests/mkbattle.py` writes `route_dummy.txt` and `route_froggit.txt`, which start a battle
directly (a route line whose buttons have bit 31 set starts battle group `b & 0xFFF` through
object `(b >> 12) & 0x7FFFF`), and `route_spikes.txt`, `route_rocks.txt` and `route_talk.txt`,
which jump to a scene (bits 31 and 30 set: `op << 24 | arg` sets `global.plot`, goes to a room,
places the player or creates an object; see `route_command` in `world.c`). The DS autoplay build
replays the same routes.

To compare compiled and interpreted runs of the full game, `python3 tools/aot.py out/ut build/aot`
compiles every entry; `make -f Makefile.host` links it, and `UT_NOAOT=1` switches it off at run
time. Screenshots (`-shots N -shotdir DIR`) and logs of both runs should be identical.

## Performance notes

The DS has a 67 MHz ARM9 with no floating-point unit and 4 MB of RAM, and the game's
scripts were written for a PC. Things that made the biggest difference:

* hardware 3D instead of a software framebuffer
* caching string hashes and lookups, interning one-character strings
* skipping trigonometry for the common zero-angle and straight-direction cases
* re-using the previous frame's polygons for text boxes whose state has not changed
* keeping the interpreter's hottest functions in ITCM
* compiling the hottest scripts to native code (one, the text writer's Draw event, runs over half
  of all bytecode instructions)
* computing unrotated sprite and glyph quads from two corners instead of four
* reading big pictures tile by tile instead of caching them whole (a room background could need
  half a megabyte), small caches, and emptying them and retrying when an allocation fails
* not building the Japanese text table the game creates at start-up but never reads in English
* per-object instance lists, kept until instances come or go, instead of scanning the whole room
  for every `obj.x`, `instance_exists` or collision check (a room with 56 spike tiles checked each
  of them against every instance, every frame)
* cached event lookups, and skipping instances that have no event of the kind being run
* integer paths where the numbers are whole: room tile culling, depth sorting (tiles sorted once
  per room), and the position of 1:1 sprites, tiles and letters (bit tests on the doubles instead
  of software floating point)
* sending each screen's picture from the vblank interrupt, so a slow game frame does not cost a
  whole extra refresh
