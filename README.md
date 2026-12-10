# 3SX

3SX Wii is a native port of *Street Fighter III: 3rd Strike* It's a continuation of [3s-decomp](https://github.com/crowded-street/3s-decomp) – a matching decompilation of 3rd Strike for PS2. 

> [!NOTE]
> 3SX is neither a recomp, nor emulation. It's native C code running directly on your hardware with no layers in between.

## Wii port

This fork adds a native Nintendo Wii build: GX renderer, full sound and music, 60 fps. See [docs/WII.md](docs/WII.md) for how to build and install it, and how the port works.

## Documentation

All documentation (including the build guide) can be found in [docs](docs) folder.


## Acknowledgments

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
