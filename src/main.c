#include "main.h"
#include "arcade/arcade.h"
#include "common.h"
#if NETPLAY_ENABLED
#include "platform/netplay/netplay.h"
#include "platform/netplay/netplay_stress.h"
#endif
#include "sf33rd/AcrSDK/common/mlPAD.h"
#include "sf33rd/AcrSDK/ps2/flps2etc.h"
#include "sf33rd/AcrSDK/ps2/flps2render.h"
#include "sf33rd/AcrSDK/ps2/foundaps2.h"
#include "sf33rd/Source/Common/MemMan.h"
#include "sf33rd/Source/Common/PPGFile.h"
#include "sf33rd/Source/Common/PPGWork.h"
#include "sf33rd/Source/Compress/zlibApp.h"
#include "sf33rd/Source/Game/effect/effect.h"
#include "sf33rd/Source/Game/engine/plcnt.h"
#include "sf33rd/Source/Game/engine/workuser.h"
#include "sf33rd/Source/Game/init3rd.h"
#include "sf33rd/Source/Game/io/gd3rd.h"
#include "sf33rd/Source/Game/io/ioconv.h"
#include "sf33rd/Source/Game/menu/menu.h"
#include "sf33rd/Source/Game/rendering/color3rd.h"
#include "sf33rd/Source/Game/rendering/dc_ghost.h"
#include "sf33rd/Source/Game/rendering/mtrans.h"
#include "sf33rd/Source/Game/rendering/texcash.h"
#include "sf33rd/Source/Game/sound/sound3rd.h"
#include "sf33rd/Source/Game/stage/bg.h"
#include "sf33rd/Source/Game/system/ramcnt.h"
#include "sf33rd/Source/Game/system/sys_sub.h"
#include "sf33rd/Source/Game/system/sys_sub2.h"
#include "sf33rd/Source/Game/system/work_sys.h"
#include "structs.h"

#include <SDL3/SDL.h>

#include <memory.h>
#include <stdbool.h>
#include <stdio.h>

s32 system_init_level;
MPP mpp_w;

static u8 dctex_linear_mem[0x800];
static u8 texcash_melt_buffer_mem[0x1000];
static u8 tpu_free_mem[0x2000];

static u8* mppMalloc(u32 size) {
    return flAllocMemory(size);
}

// Initialization

static void cpInitTask() {
    memset(&task, 0, sizeof(task));
}

Language Get_Default_Language() {
    int locale_count;
    SDL_Locale** locales = SDL_GetPreferredLocales(&locale_count);

    if (locales == NULL) {
        return LANG_ENGLISH;
    }

    Language language = LANG_ENGLISH;

    for (int i = 0; i < locale_count; i++) {
        if (SDL_strcmp(locales[i]->language, "ja") == 0) {
            language = LANG_JAPANESE;
            break;
        } else if (SDL_strcmp(locales[i]->language, "en") == 0) {
            language = LANG_ENGLISH;
            break;
        }
    }

    SDL_free(locales);
    return language;
}

static void njUserInit() {
    s32 i;
    u32 size;

    mpp_w.inGame = false;
    mpp_w.language = Get_Default_Language();
    mmSystemInitialize();
    flGetFrame(&mpp_w.fmsFrame);
    seqsInitialize(mppMalloc(seqsGetUseMemorySize()));
    ppg_Initialize(mppMalloc(0x60000), 0x60000);
    zlib_Initialize(mppMalloc(0x10000), 0x10000);
    size = flGetSpace();
    mpp_w.ramcntBuff = mppMalloc(size);
    Init_ram_control_work(mpp_w.ramcntBuff, size);

    Interrupt_Timer = 0;
    Disp_Size_H = 100;
    Disp_Size_V = 100;
    Country = 4;

    if (Country == 0) {
        while (1) {}
    }

    Init_sound_system();
    Init_bgm_work();
    sndInitialLoad();
    cpInitTask();
    cpReadyTask(TASK_INIT, Init_Task);
}

static void distributeScratchPadAddress() {
    dctex_linear = (s16*)dctex_linear_mem;
    texcash_melt_buffer = (u8*)texcash_melt_buffer_mem;
    tpu_free = (TexturePoolUsed*)tpu_free_mem;
}

#if CRS_APP_DRIVER_WII
#define INIT_STEP(msg) SDL_Log("Main_Init: " msg)
#else
#define INIT_STEP(msg)
#endif

#if CRS_APP_DRIVER_WII
void Wii_FixupCharTables(void);
void Wii_FixupExchangeTables(void);
void Wii_FixupSoundTables(void);
#endif

void Main_Init() {
#if CRS_APP_DRIVER_WII
    Wii_FixupCharTables();
    Wii_FixupExchangeTables();
    Wii_FixupSoundTables();
#endif
    INIT_STEP("Arcade_Init");
    Arcade_Init();
    INIT_STEP("flInitialize");
    const s32 fl_ok = flInitialize();
#if CRS_APP_DRIVER_WII
    SDL_Log("Main_Init: flInitialize returned %d", (int)fl_ok);
#else
    (void)fl_ok;
#endif
    INIT_STEP("flSetRenderState");
    flSetRenderState(FLRENDER_BACKCOLOR, 0);
    system_init_level = 0;
    INIT_STEP("ppgWorkInitializeApprication");
    ppgWorkInitializeApprication();
    INIT_STEP("distributeScratchPadAddress");
    distributeScratchPadAddress();
    INIT_STEP("njdp2d_init");
    njdp2d_init();
    INIT_STEP("njUserInit");
    njUserInit();
    INIT_STEP("palCreateGhost");
    palCreateGhost();
    INIT_STEP("ppgMakeConvTableTexDC");
    ppgMakeConvTableTexDC();
    INIT_STEP("appSetupBasePriority");
    appSetupBasePriority();
    INIT_STEP("done");
}

void Main_Finish() {
    Arcade_Finish();
}

// Iteration

#if CRS_APP_DRIVER_WII
int g_wii_trace = 0;

// Logs the game's task table and mode variables whenever they change (one synced line per change).
void Wii_LogGameState(unsigned long frame) {
    static unsigned long last_sig = 0;
    static unsigned last_sw = 0xFFFFFFFFu;
    {
        const unsigned sw = ((unsigned)p1sw_0 << 16) | (unsigned)p2sw_0;
        if (sw != last_sw && wii_log_sync) { // per-press logging only during start-up
            last_sw = sw;
            SDL_Log("[PAD] frame %lu game p1sw_0=0x%04x p2sw_0=0x%04x", frame, (unsigned)p1sw_0, (unsigned)p2sw_0);
        }
    }
    unsigned long sig = (unsigned long)Play_Mode * 31u + (unsigned long)Mode_Type * 17u + (unsigned long)Game_pause;
    int i;
    for (i = 0; i < 4; i++) sig = sig * 257u + G_No[i] + 3u * S_No[i] + 7u * E_No[i] + 11u * C_No[i] + 13u * D_No[i] + 17u * M_No[i];
    for (i = 0; i < 11; i++) {
        sig = sig * 131u + task[i].condition;
        sig = sig * 131u + task[i].r_no[0] + 7u * task[i].r_no[1] + 13u * task[i].r_no[2] + 29u * task[i].r_no[3];
    }
    if (sig == last_sig) return;
    last_sig = sig;
    SDL_Log("[STATE] frame %lu Play_Mode=%d Mode_Type=%d pause=%d", frame, (int)Play_Mode, (int)Mode_Type, (int)Game_pause);
    SDL_Log("[STATE]   G_No=%d,%d,%d,%d S_No=%d,%d,%d,%d E_No=%d,%d,%d,%d C_No=%d,%d,%d,%d M_No=%d,%d,%d,%d Select_Timer=%d",
            G_No[0], G_No[1], G_No[2], G_No[3], S_No[0], S_No[1], S_No[2], S_No[3], E_No[0], E_No[1], E_No[2], E_No[3],
            C_No[0], C_No[1], C_No[2], C_No[3], M_No[0], M_No[1], M_No[2], M_No[3], (int)Select_Timer);
    for (i = 0; i < 11; i++) {
        if (task[i].condition)
            SDL_Log("[STATE]   task %d cond=%d r_no=%d,%d,%d,%d fn=%p", i, (int)task[i].condition, task[i].r_no[0],
                    task[i].r_no[1], task[i].r_no[2], task[i].r_no[3], (void*)task[i].func_adrs);
    }
}
#endif


static void cpLoopTask() {
    for (int i = 0; i < 11; i++) {
        struct _TASK* task_ptr = &task[i];

        switch (task_ptr->condition) {
        case 1:
#if CRS_APP_DRIVER_WII
            if (g_wii_trace) SDL_Log("[TASK] %d run %p", i, (void*)task_ptr->func_adrs);
#endif
            task_ptr->func_adrs(task_ptr);
#if CRS_APP_DRIVER_WII
            if (g_wii_trace) SDL_Log("[TASK] %d ok", i);
#endif
            break;

        case 2:
            task_ptr->condition = 1;
            break;

        case 3:
            break;
        }
    }
}

static void appCopyKeyData() {
    // FIXME: Should PLsw be saved/restored too?
    PLsw[0][1] = PLsw[0][0];
    PLsw[1][1] = PLsw[1][0];
    PLsw[0][0] = p1sw_buff;
    PLsw[1][0] = p2sw_buff;
}

void njUserMain() {
    CPU_Time_Lag[0] = 0;
    CPU_Time_Lag[1] = 0;
    CPU_Rec[0] = 0;
    CPU_Rec[1] = 0;

    Check_Replay_Status(0, Replay_Status[0]);
    Check_Replay_Status(1, Replay_Status[1]);

    cpLoopTask();

    if ((Game_pause != 0x81) && (Mode_Type == MODE_VERSUS) && (Play_Mode == 1)) {
        if ((plw[0].wu.operator == 0) && (CPU_Rec[0] == 0) && (Replay_Status[0] == 1)) {
            p1sw_0 = 0;

            Check_Replay_Status(0, 1);
        }

        if ((plw[1].wu.operator == 0) && (CPU_Rec[1] == 0) && (Replay_Status[1] == 1)) {
            p2sw_0 = 0;

            Check_Replay_Status(1, 1);
        }
    }
}

void Main_StepFrame() {
    flSetRenderState(FLRENDER_BACKCOLOR, 0xFF000000);
    appSetupTempPriority();
    flPADGetALL();
    keyConvert();

#if NETPLAY_ENABLED
    Stress_InjectBootInput();
#endif

    if ((Play_Mode != 3 && Play_Mode != 1) || (Game_pause != 0x81)) {
        p1sw_1 = p1sw_0;
        p2sw_1 = p2sw_0;
        p3sw_1 = p3sw_0;
        p4sw_1 = p4sw_0;
        p1sw_0 = p1sw_buff;
        p2sw_0 = p2sw_buff;
        p3sw_0 = p3sw_buff;
        p4sw_0 = p4sw_buff;

        if ((task[TASK_MENU].condition == 1) && (Mode_Type == MODE_PARRY_TRAINING) && (Play_Mode == 1)) {
            const u16 sw_buff = p2sw_0;
            p2sw_0 = p1sw_0;
            p1sw_0 = sw_buff;
        }
    }

    appCopyKeyData();

    mpp_w.inGame = false;

#if NETPLAY_ENABLED
    if (Netplay_GetSessionState() != NETPLAY_SESSION_IDLE) {
        Netplay_Run();
        // Flush the 2D polygon buffer each frame when the game's normal render
        // loop isn't running, preventing the 100-item limit from overflowing.
        njdp2d_draw();
    } else {
        njUserMain();
        njdp2d_draw();
        Netplay_TickMatchmaking();
        Netplay_TickDirectP2P();
        Stress_Tick();
    }
#else
    njUserMain();
    njdp2d_draw();
#endif

    flFlip(0);
}

void Main_FinishFrame() {
    Interrupt_Timer += 1;

    Scrn_Renew();
    Irl_Family();
    Irl_Scrn();
    BGM_Server();
}

// Tasks

void cpReadyTask(TaskID num, void* func_adrs) {
    struct _TASK* task_ptr = &task[num];

    memset(task_ptr, 0, sizeof(struct _TASK));

    task_ptr->func_adrs = func_adrs;
    task_ptr->condition = 2;
}

void cpExitTask(TaskID num) {
    SDL_zero(task[num]);
}
