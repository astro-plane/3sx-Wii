// Stubs so the Wii build links.
//  * Save files (SaveInit/SaveMove): nothing is saved or loaded; the game keeps its defaults.
//  * Arcade ROM / arcade character data: the optional "arcade balance" feature is disabled.
// Replace these one at a time as real Wii implementations are written.
#if CRS_APP_DRIVER_WII

#include "arcade/arcade_char_data.h"
#include "arcade/rom/rom.h"
#include "sf33rd/AcrSDK/MiddleWare/PS2/CapSndEng/cse.h"
#include "sf33rd/Source/PS2/mc/savesub.h"

// ---- sound engine: now real (cse.c, emlShim.c, spu.c, port/sound/wii_audio.c, port/sound/adx_wii.c) ----

// ---- save files: "finished" immediately (SaveMove() <= 0 means done) ----
void SaveInit(SaveFileType file_type, SaveMode save_mode) { (void)file_type; (void)save_mode; }
s32 SaveMove() { return 0; }

// ---- arcade ROM: never present on Wii ----
const char* Rom_GetZipName(RomGame game) { (void)game; return "arcade-rom-not-supported-on-wii.zip"; }
Rom* Rom_Create(RomGame game, const char* path) { (void)game; (void)path; return NULL; }
void Rom_Destroy(Rom* rom) { (void)rom; }
RomGame Rom_GetGame(const Rom* rom) { (void)rom; return (RomGame)0; }
RomRegion Rom_GetSimm(const Rom* rom, int simm) { (void)rom; (void)simm; return (RomRegion){ 0 }; }
RomRegion Rom_GetProgram(const Rom* rom) { (void)rom; return (RomRegion){ 0 }; }
RomRegion Rom_GetGraphics(const Rom* rom) { (void)rom; return (RomRegion){ 0 }; }

void ArcadeCharData_Init(const Rom* rom) { (void)rom; }
const CharInitData* ArcadeCharData_Get(Character character) { (void)character; return NULL; }
bool ArcadeCharData_Apply3SXRenderingConventions(Character character, const void* ps2_data, size_t ps2_size) {
    (void)character; (void)ps2_data; (void)ps2_size;
    return false;
}

#endif // CRS_APP_DRIVER_WII
