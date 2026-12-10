// Controller reading for the Wii build: Astro Arcade USB pads (astropad.h), Classic Controller/Wiimote, GameCube pads.
// Exposes plain bit masks to C (wii_input_map.c turns them into the game's Input_ButtonState).
#include "astropad.h"
#include "bootdol.h" // (shared with the launcher: starts another DOL from the card)
#include "home.h"    // (BootDolPath)
#include <new>
#include <gccore.h>
#include <wiiuse/wpad.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

extern "C" int wii_log_sync;
#define WII_LOG_SYNC() do { if (wii_log_sync) { fflush(stdout); fsync(fileno(stdout)); } } while (0)

static unsigned g_bits[2];
static int g_conn[2];

static unsigned FromWpad(int ch, int* conn) {
    u32 type = 0;
    if (WPAD_Probe(ch, &type) != WPAD_ERR_NONE) { *conn = 0; return 0; }
    *conn = 1;
    unsigned b = 0;
    WPADData* d = WPAD_Data(ch);
    if (!d) return 0;
    if (type == WPAD_EXP_CLASSIC) {
        const u32 h = d->btns_h;
        if (h & WPAD_CLASSIC_BUTTON_UP) b |= astropad::kUp;
        if (h & WPAD_CLASSIC_BUTTON_DOWN) b |= astropad::kDown;
        if (h & WPAD_CLASSIC_BUTTON_LEFT) b |= astropad::kLeft;
        if (h & WPAD_CLASSIC_BUTTON_RIGHT) b |= astropad::kRight;
        if (h & WPAD_CLASSIC_BUTTON_B) b |= astropad::kB1;
        if (h & WPAD_CLASSIC_BUTTON_A) b |= astropad::kB2;
        if (h & (WPAD_CLASSIC_BUTTON_FULL_R | WPAD_CLASSIC_BUTTON_ZR)) b |= astropad::kB3;
        if (h & WPAD_CLASSIC_BUTTON_Y) b |= astropad::kB4;
        if (h & WPAD_CLASSIC_BUTTON_X) b |= astropad::kB5;
        if (h & (WPAD_CLASSIC_BUTTON_FULL_L | WPAD_CLASSIC_BUTTON_ZL)) b |= astropad::kB6;
        if (h & WPAD_CLASSIC_BUTTON_PLUS) b |= astropad::kStart;
        if (h & WPAD_CLASSIC_BUTTON_MINUS) b |= astropad::kCoin;
        if (h & WPAD_CLASSIC_BUTTON_HOME) b |= astropad::kHome;
    } else {
        // Wiimote held sideways: d-pad rotated, 2 / 1 / B / A as face buttons.
        const u32 h = d->btns_h;
        if (h & WPAD_BUTTON_RIGHT) b |= astropad::kUp;
        if (h & WPAD_BUTTON_LEFT) b |= astropad::kDown;
        if (h & WPAD_BUTTON_UP) b |= astropad::kLeft;
        if (h & WPAD_BUTTON_DOWN) b |= astropad::kRight;
        if (h & WPAD_BUTTON_2) b |= astropad::kB1;
        if (h & WPAD_BUTTON_1) b |= astropad::kB2;
        if (h & WPAD_BUTTON_B) b |= astropad::kB3;
        if (h & WPAD_BUTTON_A) b |= astropad::kB4;
        if (h & WPAD_BUTTON_PLUS) b |= astropad::kStart;
        if (h & WPAD_BUTTON_MINUS) b |= astropad::kCoin;
        if (h & WPAD_BUTTON_HOME) b |= astropad::kHome;
    }
    return b;
}

static unsigned FromGC(int ch, u32 present) {
    if (!(present & (1u << ch))) return 0;
    const u16 h = PAD_ButtonsHeld(ch);
    const s8 x = PAD_StickX(ch), y = PAD_StickY(ch);
    unsigned b = 0;
    if ((h & PAD_BUTTON_UP) || y > 40) b |= astropad::kUp;
    if ((h & PAD_BUTTON_DOWN) || y < -40) b |= astropad::kDown;
    if ((h & PAD_BUTTON_LEFT) || x < -40) b |= astropad::kLeft;
    if ((h & PAD_BUTTON_RIGHT) || x > 40) b |= astropad::kRight;
    if (h & PAD_BUTTON_B) b |= astropad::kB1;
    if (h & PAD_BUTTON_A) b |= astropad::kB2;
    if (h & PAD_TRIGGER_R) b |= astropad::kB3;
    if (h & PAD_BUTTON_Y) b |= astropad::kB4;
    if (h & PAD_BUTTON_X) b |= astropad::kB5;
    if (h & PAD_TRIGGER_L) b |= astropad::kB6;
    if (h & PAD_BUTTON_START) b |= astropad::kStart;
    if (h & PAD_TRIGGER_Z) b |= astropad::kCoin;
    return b;
}

extern "C" void WiiInput_Init(void) {
    PAD_Init();
    WPAD_Init();
    WPAD_SetDataFormat(WPAD_CHAN_ALL, WPAD_FMT_BTNS_ACC_IR);
    astropad::Start();
    printf("[PAD] init: astropad found=%d status: %s\n", (int)astropad::Found(0), astropad::g_status);
    WII_LOG_SYNC();
}

extern "C" void WiiInput_Poll(void) {
    if (astropad::Poll()) {
        printf("[PAD] astropad status: %s | %s\n", astropad::g_status, astropad::g_status2);
        WII_LOG_SYNC();
    }
    const u32 gcpresent = PAD_ScanPads();
    WPAD_ScanPads();
    {
        static unsigned polls = 0;
        if ((polls++ % 300) == 0 && polls < 3000) { // every 5 s for the first 50 s
            u32 t0 = 0, t1 = 0;
            const int w0 = WPAD_Probe(0, &t0), w1 = WPAD_Probe(1, &t1);
            printf("[PAD] status: astropad0=%d astropad1=%d (%s) wiimote0=%d(type %u) wiimote1=%d gc=0x%x\n",
                   (int)astropad::Found(0), (int)astropad::Found(1), astropad::g_status, w0, (unsigned)t0, w1,
                   (unsigned)gcpresent);
            WII_LOG_SYNC();
        }
    }
    for (int i = 0; i < 2; i++) {
        int wc = 0;
        unsigned b = astropad::Bits(i) | FromWpad(i, &wc) | FromGC(i, gcpresent);
        if (b != g_bits[i] && 0) { // per-press logging off (costs SD writes during play)
            printf("[PAD] player %d bits=0x%03x (astropad found=%d wpad=%d)\n", i, b, (int)astropad::Found(i), wc);
            WII_LOG_SYNC();
        }
        g_bits[i] = b;
        g_conn[i] = (i == 0) || astropad::Found(i) || wc || (gcpresent & (1u << i));
    }
}

extern "C" unsigned WiiInput_Bits(int id) { return (id >= 0 && id < 2) ? g_bits[id] : 0; }
extern "C" int WiiInput_Connected(int id) { return (id >= 0 && id < 2) ? g_conn[id] : 0; }

// HOME on any controller asks to leave: the game stops and the launcher starts again
extern "C" int WiiInput_HomePressed(void) {
    return ((g_bits[0] | g_bits[1]) & astropad::kHome) != 0;
}

extern "C" void Wii_ReturnToLauncher(void) {
    astropad::Stop(); // (the pad is let go, or the launcher cannot open it again)
    const char* err = BootDol(BootDolPath(), [](u32 sz) -> void* { return ::operator new(sz, std::nothrow); });
    printf("could not return to the launcher: %s\n", err);
    fflush(stdout);
}
