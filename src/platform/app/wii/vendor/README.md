# Vendored Astro Arcade code

These files are shared with the Astro Arcade Wii launcher and its other native ports. They're copied here so the Wii build of 3SX is self-contained.

| File | What it does |
|---|---|
| `astropad.h` | Driver for the Astro City Mini USB arcade pad (HID reports read on a thread), plus the button bit layout (`kUp`, `kB1`…`kB6`, `kStart`, `kCoin`, `kHome`) that `wii_input.cpp` uses for every controller type. |
| `mem2_c.cpp` | Allocator that serves allocations of 64 KB and up from the Wii's 64 MB MEM2 and leaves small ones in newlib's MEM1 heap. Wired in with `-Wl,--wrap=malloc,free,calloc,realloc` (see `Makefile.wii`). **Not thread-safe:** in 3SX only the main thread allocates and frees. |
| `bootdol.h` | Loads and starts another DOL from the SD card (used to return to the launcher on HOME). |
| `home.h` | Finds the boot device and the launcher's path (`sd:/apps/cps2/boot.dol`). |

`Makefile.wii` picks these up through `VENDOR_DIR`. Override `ASTROPAD_DIR` or `MEM2_SRC` on the make command line to build against another copy.
