#ifndef WII_RENDERER_H
#define WII_RENDERER_H

#include "core/render_primitives.h"

void WiiRenderer_Init();
void WiiRenderer_Shutdown();
void WiiRenderer_BeginFrame();
void WiiRenderer_RenderFrame();
void WiiRenderer_EndFrame();

void WiiRenderer_CreateTexture(unsigned int th);
void WiiRenderer_DestroyTexture(unsigned int texture_handle);
void WiiRenderer_UnlockTexture(unsigned int th);
void WiiRenderer_CreatePalette(unsigned int ph);
void WiiRenderer_DestroyPalette(unsigned int palette_handle);
void WiiRenderer_UnlockPalette(unsigned int ph);
void WiiRenderer_SetTexture(unsigned int th);
void WiiRenderer_DrawTexturedQuad(const Sprite* sprite, unsigned int color);
void WiiRenderer_DrawSprite(const Sprite* sprite, unsigned int color);
void WiiRenderer_DrawSprite2(const Sprite2* sprite2);
void WiiRenderer_DrawSolidQuad(const Quad* quad, unsigned int color);

#endif
