# 3SX on the Nintendo Wii

This fork runs 3SX natively on the Wii: the game code is compiled for the Wii's PowerPC CPU and drawn with the Wii GPU (GX). There's no emulation of the PS2 CPU or graphics chip. It runs at a steady 60 fps at the game's native 384x224 resolution, output as 240p, with full sound and music.

It was made for the Astro Arcade launcher (a Wii front end for native arcade ports) but also runs on its own from the Homebrew Channel.

> [!IMPORTANT]
> You need your own legally obtained copy of *Street Fighter III: 3rd Strike* for PlayStation 2. No game data is included in this repository.

## Contents

- [Credits](#credits)
- [Building](#building)
- [Installing on the SD card](#installing-on-the-sd-card)
- [Controls](#controls)
- [What works](#what-works)
- [How the port works](#how-the-port-works)
- [Debugging and the log](#debugging-and-the-log)
- [Source layout](#source-layout)

## Credits

The Wii port builds on [3SX](https://github.com/crowded-street/3sx) by Crowded Street, and especially on its PSP port: the Wii renderer was written from the PSP renderer (`src/platform/video/psp`), and the app driver and file streaming from the PSP app driver (`src/platform/app/psp`). Toolchain and libraries: devkitPro's devkitPPC, libogc and libfat.

## Building

### Requirements

- [devkitPro](https://devkitpro.org/wiki/Getting_Started) with the `wii-dev` group: devkitPPC, libogc, libfat and the Wii portlibs (zlib).
- `DEVKITPRO` and `DEVKITPPC` set in your environment (the devkitPro installer does this; on macOS and Linux they're usually `/opt/devkitpro` and `/opt/devkitpro/devkitPPC`).
- GNU make.

On macOS or Linux, after installing devkitPro's pacman:

```bash
sudo dkp-pacman -S wii-dev ppc-zlib
```

### Build

From the repository root:

```bash
make -f Makefile.wii
```

The output is `build-wii/boot.dol` (and `build-wii/3sx.elf` with debug symbols). `make -f Makefile.wii dist` also packs `build-wii/3sx-wii.zip` (`apps/3sx/boot.dol`, `apps/3sx/meta.xml`, `cps2/3sx/assets/`), ready to unzip onto an SD card; that's the file for the Releases page. A parallel build works too: `make -f Makefile.wii -j8`. `make -f Makefile.wii clean` removes `build-wii/`.

The Wii build doesn't use CMake or SDL. `Makefile.wii` compiles every C file under `src/` except the PC, PSP, ImGui, netplay and test code, and the few port files that the Wii replaces (see `EXCLUDE_DIRS` / `EXCLUDE_FILES` at the top of the Makefile).

## Installing on the SD card

1. Unzip `3sx-wii.zip` to the root of the SD card. Or by hand: copy `build-wii/boot.dol` and `src/platform/app/wii/hbc/meta.xml` to `sd:/apps/3sx/`, and the repository's `assets/` folder to `sd:/cps2/3sx/assets/` (button glyphs for the input display).
2. Copy `THIRD/SF33RD.AFS` from your PS2 disc to `sd:/cps2/3sx/SF33RD.AFS`. Tested disc: Japanese release, **SLPM-65621** (`SF33RD.AFS` 642,492,416 bytes, MD5 `cc788f2ba398c7e464736f4b6d00bc82`). Other releases are untested.

```
sd:/
├── apps/3sx/boot.dol
└── cps2/3sx/
    ├── SF33RD.AFS
    ├── assets/
    └── 3sx.log        (written by the game)
```

The data path is set by `WII_DATA_DIR` in `src/port/wii_shim.c` and `WII_AFS_PATH` / `WII_LOG_PATH` in `src/platform/app/wii/wii_app.c`.

Pressing **HOME** returns to the Astro Arcade launcher at `sd:/apps/cps2/boot.dol`. If that isn't there, the game just exits.

## Controls

Two players. The game sees a PS2-style pad: the bottom row of buttons is kicks and the top row is punches.

| Game | Astro City Mini USB pad | Classic Controller | GameCube pad | Wii Remote (sideways) |
|---|---|---|---|---|
| Light / Medium / Heavy Kick | D / E / F | B / A / R or ZR | B / A / R | 2 / 1 / B |
| Light / Medium / Heavy Punch | A / B / C | Y / X / L or ZL | Y / X / L | A / – / – |
| Start | Start | + | Start | + |
| Coin / Back | Select | − | Z | − |
| Back to launcher | – | HOME | – | HOME |

The USB pad driver is `src/platform/app/wii/vendor/astropad.h`; the other pads are read in `wii_input.cpp`, and `wii_input_map.c` maps everything onto the game's buttons.

## What works

- The game plays through: attract mode, menus, character select and fights.
- 60 fps with no frame skipping, and no hitches during fights. The only slow frames left are a few one-off ones during loading at screen changes.
- Sharp native 384x224 picture in 240p (NTSC, PAL 60 Hz and PAL-M; picked from the console's TV setting).
- Sound effects and music (all ADX tracks, seamless loops).
- USB arcade pad, Classic Controller, GameCube pad and Wii Remote.

Not done yet:

- **Saving.** Settings and records aren't saved (`src/port/wii_stubs.c`).
- The optional arcade-ROM "arcade balance" feature is disabled.
- Netplay, training-mode extras and the PC configuration menus aren't part of the Wii build.

## How the port works

3SX is a decompilation of the PS2 version, so the game logic is plain C, but it expects a little-endian PS2: a PS2 graphics chip, a PS2 sound chip and asynchronous disc reads. The Wii is big-endian PowerPC with very different hardware. The port has four parts: byte order, graphics, file loading and sound. A fifth, threading, ties them together.

### 1. Byte order (big-endian)

The PS2 is little-endian and the Wii is big-endian, so any data read from memory as a different type than it was written breaks. There were four kinds of problem:

- **Game data files.** Everything in `SF33RD.AFS` is little-endian PS2 data. `Wii_FixupFile` (`src/port/wii_endian.c`) byte-swaps each file as it finishes loading, based on the file's type. ADX music files are left alone: they're already big-endian.
- **Tables compiled into the program** (character tables, exchange tables, sound bank tables) are swapped once at start-up: `Wii_FixupCharTables`, `Wii_FixupExchangeTables` and `Wii_FixupSoundTables`, called from `Main_Init`.
- **Unions and bitfields** that the game reads in more than one way have their member order reversed under `CRS_BIG_ENDIAN` (`src/structs.h` and friends).
- **Word copies into structs.** The game copies character data into its `WORK` struct as 32-bit words. On big-endian, the members inside each word are reversed, so the copy has to start at a different member. The one-line fix in `setupCharTableData` (`charset.c`, `&wk->cg_se` instead of `&wk->cg_type`) was what made the fighters' sprites appear.

### 2. Graphics: a GX renderer (`src/platform/video/wii/wii_renderer.c`)

The game draws through the renderer interface in `src/core/renderer.c` (textured sprites, quads, palettes). The Wii renderer implements it with GX:

- **Native resolution.** The game renders at its own 384x224 into a 384-wide framebuffer, and the video interface scales it to the screen in hardware. Output is 240p (double-strike progressive) with the vertical blur filter off, so the picture is as sharp as the original. The mode is picked from the console's TV setting.
- **Texture formats.** Game textures stay in the game's PS2 formats in memory. Each one is converted to a GX format the first time it's drawn, or after it changes: 8-bit and 4-bit indexed become CI8/CI4 tiles, and 16/32-bit colour becomes RGB5A3/RGBA8. Palettes become RGB5A3 lookup tables. CI8 and CI4 have fast tile-copy paths.
- **Pipelined frames.** The CPU builds frame N+1 while the GPU draws frame N. Each frame ends with a draw-sync token, and a texture or palette buffer the GPU may still be reading is never overwritten in place: palettes have two buffers that swap, and textures get a fresh buffer while the old one is freed once the GPU has passed that frame. There are three framebuffers.
- **Sprite pages: updating only the changed blocks.** This was the biggest speed fix. 3SX decodes fighter animation cells (8x8, 16x16 or 32x32 pixels) on the fly into a staging copy of a 256x256 texture page, then copies the whole page into the texture. On the PS2 that copy was a free DMA. On the Wii each changed page cost a 64 KB copy plus a full 64 KB re-conversion to GX tiles, and with 10–14 pages changing in one frame (fight start, big moves) the frame doubled to 33 ms. Now:
  1. `ppgRenewDotDataSeqs` (`PPGFile.c`) marks which 16x16 blocks of a page it wrote, in a 32-byte bitmap per texture.
  2. `ppgRenewTexChunkSeqs` calls `flWiiRenewTextureBlocks` (`flps2vram.c`), which copies only the marked blocks into the texture.
  3. `WiiRenderer_UpdateTextureBlocks` re-tiles only those blocks inside the existing GX texture and flushes just those cache lines.

  If the GPU might still be reading the texture, or the page isn't a standard 256-wide 8-bit or 16-bit page, it falls back to the full conversion.

### 3. File loading: a loader thread (`src/port/io/afs_wii.c`)

The game loads files the PS2 way: it starts a read, then checks every frame whether the read has finished. The first Wii version did the actual SD read inside that per-frame check, so a slow SD read (37 ms, sometimes 250 ms) stalled the frame.

Now a loader thread owns the archive file and does every read, 32 KB at a time, plus the byte-swap fixups. The game thread never waits on the SD card: if a read isn't done, the game just sees "still loading" and checks again next frame, as it did on the PS2. Stopping or closing a request waits if the loader is in the middle of writing that request's buffer, so a buffer is never freed under it. Loading is also faster than before, because the loader reads whenever the game is idle instead of a fixed 16 KB per frame.

### 4. Sound and music

- **Sound effects.** The game's PS2 sound driver (eml: `emlShim`, `emlTSB`, `emlRefPhd`, `cse`) runs unchanged on an emulated PS2 sound chip (`src/port/sound/spu.c`: 48 voices, 2 MB of sound RAM). Sample banks are byte-swapped when they're uploaded. `SPU_Mix` runs the driver's tick every 192 samples, so the sound driver is clocked by the audio output, not the video frame.
- **Music.** `src/port/sound/adx_wii.c` replaces `adx.c` and `adx_decoder.c`. A music thread reads ADX files from the SD card (through its own handle on the archive) and decodes them into a PCM ring buffer about 0.7 s long, kept roughly 400 ms full. A song starts as soon as its first 32 KB has arrived. The game thread only sends commands (play, queue, stop) through a lock-free queue. A generation counter makes stop and song changes instant and never lets stale audio play. The Wii's memory allocator isn't thread-safe, so the music thread never allocates or frees: the game thread allocates the track buffers and frees the finished ones it gets back through a second queue.
- **Output** (`src/port/sound/wii_audio.c`): 48 kHz stereo through audio DMA, with three buffers of 512 frames (10.7 ms each). When a buffer finishes, the audio thread mixes the next one: sound effects first, then music added on top at the music volume.

### 5. Threads

| Thread | Priority | Job |
|---|---|---|
| Audio | 80 | Mixes the next audio buffer when the hardware asks for it |
| Music | 70 | Reads and decodes ADX music into the PCM ring |
| Game (main) | 64 | Game logic and GX drawing |
| Loader | 60 | Reads game files from the SD card and byte-swaps them |
| Log | 30 | Writes the log to the SD card about once a second |

The loader and log threads sit below the game, so they only use the CPU while the game waits for vsync. An SD read spends most of its time waiting on the Wii's I/O processor anyway. The music thread sits above the game so the music never runs dry.

### Memory

Large allocations (64 KB and up: the game's big buffers and texture pages) come from the Wii's 64 MB MEM2 through `vendor/mem2_c.cpp`, wired in with `-Wl,--wrap=malloc` and friends. Small ones stay in newlib's MEM1 heap.

## Debugging and the log

The game writes `sd:/cps2/3sx/3sx.log`:

- **Line 1** is the build stamp (`3SX Wii: start, build <date> <time>`). Check it to be sure the card has the build you think it has. It only changes when `wii_app.c` is recompiled.
- During start-up, every line is written straight to the card, so a crash during boot still leaves a trail. After `game init done`, log lines go into a memory ring and a background thread writes them out about once a second. A fatal error drains the ring before the program stops.
- `[SND]` lines confirm the sound tables were swapped and audio output started.
- Every 120 frames there's a timing summary.
- A `[SLOW]` line is written for any frame over 20 ms. It shows game time, how long the game thread waited on the card (should be about 0), loader read time, decompression, GPU wait and texture conversions, which tells you what made that frame slow.

## Source layout

| Path | What it is |
|---|---|
| `Makefile.wii` | The Wii build |
| `src/platform/app/wii/wii_app.c` | Start-up, main loop, frame timing, logging |
| `src/platform/app/wii/wii_input.cpp`, `wii_input_map.c` | Controllers; HOME returns to the launcher |
| `src/platform/app/wii/compat/SDL3/` | A small stand-in for the SDL3 utility functions the game code uses (no SDL on the Wii) |
| `src/platform/app/wii/vendor/` | Shared Astro Arcade code: USB pad, MEM2 allocator, launcher hand-off (see its README) |
| `src/platform/video/wii/wii_renderer.c` | The GX renderer |
| `src/port/io/afs_wii.c` | AFS archive reader with the loader thread |
| `src/port/sound/adx_wii.c` | ADX music thread |
| `src/port/sound/wii_audio.c` | Audio output, SDL mutex stand-ins, sound table byte-swapping |
| `src/port/sound/spu.c` | PS2 sound chip emulation (shared with PC; Wii mixing path under `CRS_APP_DRIVER_WII`) |
| `src/port/wii_endian.c` | Byte-swapping of game data files and compiled-in tables |
| `src/port/wii_shim.c` | Fixed SD card paths and configuration defaults |
| `src/port/wii_stubs.c` | Stubs for saving and the arcade ROM feature |

Changes to shared game code are kept behind `CRS_APP_DRIVER_WII` or `CRS_BIG_ENDIAN`, so the PC build is unaffected.
