// where the data lives: sd:/cps2, or usb:/cps2 when the program was started with everything on a USB stick (no SD card, or none with a cps2 folder)
#pragma once
#include <sys/stat.h>
#include <cstdio>
#include <cstring>
#include <unistd.h>
static char g_home[16] = "sd:/cps2";
static char g_dev[8] = "sd:";
static void InitHome() {
    // the USB stick can take a few seconds to show up after fatInitDefault(): poll for ~5 s (250 ms steps)
    struct stat st;
    for (int tries = 0; tries < 20; tries++) {
        if (stat("sd:/cps2", &st) == 0) return;
        if (stat("usb:/cps2", &st) == 0) {
            strcpy(g_home, "usb:/cps2");
            strcpy(g_dev, "usb:");
            return;
        }
        usleep(250000);
    }
}
// a path under the data folder (the last 8 results stay valid)
static const char *HP(const char *tail) {
    static char b[8][112];
    static int i;
    i = (i + 1) & 7;
    snprintf(b[i], sizeof b[i], "%s%s", g_home, tail);
    return b[i];
}
static const char *BootDolPath() {
    static char b[48];
    snprintf(b, sizeof b, "%s/apps/cps2/boot.dol", g_dev);
    return b;
}
