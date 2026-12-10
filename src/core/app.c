#include "core/app.h"

#if CRS_APP_DRIVER_SDL
#include "platform/app/sdl/sdl_app.h"
#elif CRS_APP_DRIVER_PSP
#include "platform/app/psp/psp_app.h"
#elif CRS_APP_DRIVER_WII
#include "platform/app/wii/wii_app.h"
#endif

bool App_SupportsExit() {
#if CRS_APP_DRIVER_SDL || CRS_APP_DRIVER_PSP || CRS_APP_DRIVER_WII
    return true;
#else
    return false;
#endif
}

void App_Exit() {
#if CRS_APP_DRIVER_SDL
    SDLApp_Exit();
#elif CRS_APP_DRIVER_PSP
    PSPApp_Exit();
#elif CRS_APP_DRIVER_WII
    WiiApp_Exit();
#endif
}
