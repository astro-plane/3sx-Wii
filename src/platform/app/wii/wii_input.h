#ifndef WII_INPUT_H
#define WII_INPUT_H
#include "core/input.h"
#ifdef __cplusplus
extern "C" {
#endif
void WiiInput_Init(void);
void WiiInput_Poll(void);
unsigned WiiInput_Bits(int id);
int WiiInput_Connected(int id);
bool WiiInput_IsGamepadConnected(int id);
void WiiInput_GetButtonState(int id, Input_ButtonState* state);
#ifdef __cplusplus
}
#endif
#endif
