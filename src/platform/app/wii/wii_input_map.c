// Maps the Wii pad bit masks (astropad bit layout) onto the PS2-style Input_ButtonState the game expects.
// Bottom row = kicks (cross, circle, R2), top row = punches (square, triangle, R1).
#include "platform/app/wii/wii_input.h"

enum { kUp = 1, kDown = 2, kLeft = 4, kRight = 8, kB1 = 16, kB2 = 32, kB3 = 64, kB4 = 128, kB5 = 256, kB6 = 512, kStart = 1024, kCoin = 2048 };

bool WiiInput_IsGamepadConnected(int id) {
    return WiiInput_Connected(id) != 0;
}

void WiiInput_GetButtonState(int id, Input_ButtonState* s) {
    const unsigned b = WiiInput_Bits(id);
    *s = (Input_ButtonState){ 0 };
    s->dpad_up = (b & kUp) != 0;
    s->dpad_down = (b & kDown) != 0;
    s->dpad_left = (b & kLeft) != 0;
    s->dpad_right = (b & kRight) != 0;
    s->south = (b & kB1) != 0;
    s->east = (b & kB2) != 0;
    s->right_trigger = (b & kB3) ? 32767 : 0;
    s->west = (b & kB4) != 0;
    s->north = (b & kB5) != 0;
    s->right_shoulder = (b & kB6) != 0;
    s->start = (b & kStart) != 0;
    s->back = (b & kCoin) != 0;
}
