# 3SX

3SX Wii is a native port of *Street Fighter III: 3rd Strike* It's a continuation of [3s-decomp](https://github.com/crowded-street/3s-decomp) – a matching decompilation of 3rd Strike for PS2. 

> [!NOTE]
> 3SX is neither a recomp, nor emulation. It's native C code running directly on your hardware with no layers in between.

## Wii port

This fork adds a native **Nintendo Wii** build of 3SX: GX renderer, full sound and music, 60 fps. You need your own PS2 copy of the game; no game data is included.

### Build

1. Install [devkitPro](https://devkitpro.org/wiki/Getting_Started), then the Wii tools:

    ```bash
    sudo dkp-pacman -S wii-dev ppc-zlib
    ```

2. Clone and build:

    ```bash
    git clone https://github.com/astro-plane/3sx-Wii
    cd 3sx-Wii
    make -f Makefile.wii -j8
    ```

    This makes `build-wii/boot.dol`. `make -f Makefile.wii dist` also packs `build-wii/3sx-wii.zip`, ready to unzip onto an SD card.

### Install

#### Game data you need

The port reads the game's data archive, `SF33RD.AFS`, from the PS2 disc. It was made and tested with this disc:

| | |
|---|---|
| Game | *Street Fighter III: 3rd Strike – Fight for the Future* (PlayStation 2, **Japan**) |
| Serial | **SLPM-65621** |
| Disc image name (Redump) | `Street Fighter III - 3rd Strike - Fight for the Future (Japan).iso` |
| File to copy | `THIRD/SF33RD.AFS` from the disc |
| Size | 642,492,416 bytes |
| MD5 | `cc788f2ba398c7e464736f4b6d00bc82` |

Other releases (USA, Europe, the *Street Fighter Anniversary Collection*) are **untested** on Wii; if your `SF33RD.AFS` has a different size or MD5 it may not work. To get the file, open your own disc image (7-Zip, or mount it on macOS) and copy `THIRD/SF33RD.AFS` out. Check it with `md5 SF33RD.AFS` (macOS) or `md5sum SF33RD.AFS` (Linux).


1. Unzip `3sx-wii.zip` (from the build or the [Releases](https://github.com/astro-plane/3sx-Wii/releases) page) to the root of your SD card.
2. Copy `THIRD/SF33RD.AFS` from your PS2 disc to `sd:/cps2/3sx/SF33RD.AFS`.
3. Start **3SX** from the Homebrew Channel or the Astro Arcade launcher.

Controls, what works, and a full write-up of how the port works are in [docs/WII.md](docs/WII.md).

## Documentation

All documentation (including the build guide) can be found in [docs](docs) folder.


## Acknowledgments

The Wii port is built on the work of the [3SX](https://github.com/crowded-street/3sx) team at Crowded Street, and in particular on 3SX's **PSP port** (`src/platform/app/psp`, `src/platform/video/psp`). The Wii renderer started from the PSP renderer, and the Wii app loop, file streaming and 16 KB-per-frame loading scheme started from the PSP driver. Thanks also to [devkitPro](https://devkitpro.org) for devkitPPC, libogc and libfat.

This project uses:
- [GekkoNet](https://github.com/HeatXD/GekkoNet) for P2P rollback netcode
- [SDL3](https://github.com/libsdl-org/SDL) for window management, input handling, sound output and rendering
- SDL_net for P2P connections
- [libcdio / libiso9660](https://github.com/libcdio/libcdio) for .iso file reading
- [zlib](https://zlib.net) for file decompression
- [argparse](https://github.com/cofyc/argparse) for parsing CLI arguments
- [minizip-ng](https://github.com/zlib-ng/minizip-ng) for unzipping
- [TF-PSA-Crypto](https://github.com/Mbed-TLS/TF-PSA-Crypto) for checksum calculation
- [stb](https://github.com/nothings/stb) for data structures
- [Dear ImGui](https://github.com/ocornut/imgui) for debug UI
