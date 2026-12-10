// Wii replacements for the small port/ services that need SDL storage and paths:
// Resources_*, Paths_*, Cache_* and Config_*. Everything is fixed-path and read-only.
// Cache_* reports "nothing cached" so the game never relies on a disk cache.
#if CRS_APP_DRIVER_WII

#include "port/config/config.h"
#include "port/io/cache.h"
#include "port/paths.h"
#include "port/resources.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// Folder on the SD card holding SF33RD.AFS. Change to match the launcher's layout.
#define WII_DATA_DIR "sd:/cps2/3sx/"

// ---- paths / resources ----

const char* Paths_GetPrefPath() {
    return WII_DATA_DIR;
}

const char* Paths_GetBasePath() {
    return WII_DATA_DIR;
}

char* Paths_GetCachePath(const char* file_path) {
    const size_t n = strlen(WII_DATA_DIR) + strlen(file_path) + 1;
    char* out = malloc(n);
    if (out) snprintf(out, n, "%s%s", WII_DATA_DIR, file_path);
    return out;
}

SDL_Storage* Paths_OpenUserStorage(SDL_PropertiesID props) {
    (void)props;
    return NULL;
}

char* Resources_GetPath(const char* file_path) {
    return Paths_GetCachePath(file_path);
}

const char* Resources_GetAFSPath() {
    static char* path = NULL;
    if (path == NULL) path = Resources_GetPath("SF33RD.AFS");
    return path;
}

bool Resources_Check() {
    FILE* f = fopen(Resources_GetAFSPath(), "rb");
    if (f == NULL) return false;
    fclose(f);
    return true;
}

bool Resources_RunResourceCopyingFlow() {
    // No disc reading on Wii: SF33RD.AFS must already be on the SD card.
    return false;
}

// ---- cache: nothing is ever cached ----

void Cache_Init(size_t read_chunk_size) { (void)read_chunk_size; }
void Cache_Finish() {}
const char* Cache_GetPath(CacheFile file) { (void)file; return ""; }
char* Cache_GetFullPath(CacheFile file) { (void)file; return NULL; }
bool Cache_Exists(CacheFile file) { (void)file; return false; }
size_t Cache_GetSize(CacheFile file) { (void)file; return 0; }
bool Cache_Write(CacheFile file, const void* data, size_t size) { (void)file; (void)data; (void)size; return false; }
void Cache_RunServer() {}
CacheHandle Cache_Open(CacheFile file) { (void)file; return -1; }
void Cache_Read(CacheHandle handle, void* buf) { (void)handle; (void)buf; }
void Cache_ReadSync(CacheHandle handle, void* buf) { (void)handle; (void)buf; }
void Cache_Stop(CacheHandle handle) { (void)handle; }
void Cache_Close(CacheHandle handle) { (void)handle; }
CacheReadState Cache_GetState(CacheHandle handle) { (void)handle; return CACHE_READ_STATE_ERROR; }

// ---- config: fixed defaults (same as the PC defaults, minus window options) ----

void Config_Init() {}
void Config_Destroy() {}

bool Config_GetBool(const char* key) {
    // fullscreen=true; draw-players-above-hud and arcade-balance default to false
    return !strcmp(key, CFG_KEY_FULLSCREEN);
}

int Config_GetInt(const char* key) {
    if (!strcmp(key, CFG_KEY_WINDOW_WIDTH)) return 640;
    if (!strcmp(key, CFG_KEY_WINDOW_HEIGHT)) return 480;
    return 0; // scanlines off
}

const char* Config_GetString(const char* key) {
    (void)key;
    return "nearest";
}

#endif // CRS_APP_DRIVER_WII
