/* PSP side of the port: screens through the GU, buttons, pen, sound thread. */
#include <pspkernel.h>
#include <pspdisplay.h>
#include <pspctrl.h>
#include <pspgu.h>
#include <pspaudio.h>
#include <pspfpu.h>
#include <psppower.h>
#include "nds.h"

PSP_MODULE_INFO("nsmb", 0, 1, 0);
PSP_MAIN_THREAD_ATTR(PSP_THREAD_ATTR_USER | PSP_THREAD_ATTR_VFPU);
PSP_MAIN_THREAD_STACK_SIZE_KB(2048);
PSP_HEAP_SIZE_KB(1024);

u32 prof[4];
u32 now_us(void) { return sceKernelGetSystemTimeLow(); }

/* ---- sound: a ring filled by the game and emptied by a thread ---- */
#define CHUNK 512
#define RING 8192                           /* a power of two */
static s16 ring[RING][2] __attribute__((aligned(64)));
static volatile u32 ring_in, ring_out;
static volatile int quit;
static int sound_thread(SceSize n, void *a) {
    static s16 buf[2][CHUNK][2] __attribute__((aligned(64))); int k = 0;
    if (sceAudioSRCChReserve(CHUNK, SOUND_RATE, 2) < 0) { printf("no sound channel\n"); return 0; }
    while (!quit) {
        int ready = ring_in - ring_out >= CHUNK;
        for (int i = 0; i < CHUNK; i++) for (int c = 0; c < 2; c++) buf[k][i][c] = ready ? ring[(ring_out + i) & (RING - 1)][c] : 0;
        if (ready) ring_out += CHUNK;
        sceAudioSRCOutputBlocking(PSP_AUDIO_VOLUME_MAX, buf[k]);
        k ^= 1;
    }
    sceAudioSRCChRelease();
    return 0;
}
static void play(void) {
    for (int i = 0; i < sound_count && ring_in - ring_out < RING; i++, ring_in++) { ring[ring_in & (RING - 1)][0] = sound_out[i][0]; ring[ring_in & (RING - 1)][1] = sound_out[i][1]; }
}

/* ---- home button ---- */
static int on_exit(int a, int b, void *c) { quit = 1; return 0; }
static int callback_thread(SceSize n, void *a) {
    sceKernelRegisterExitCallback(sceKernelCreateCallback("exit", on_exit, 0));
    sceKernelSleepThreadCB();
    return 0;
}

static u32 list[4096] __attribute__((aligned(64)));
static void picture(int which, float x, float y, float w, float h) {
    typedef struct { float u, v, x, y, z; } Corner;
    Corner *c = sceGuGetMemory(2 * sizeof *c);
    c[0] = (Corner){0, 0, x, y, 0}; c[1] = (Corner){256, 191.5f, x + w, y + h, 0};       /* smoothing must not reach the row below the picture */
    sceGuTexImage(0, 256, 256, 256, screen[which]);
    sceGuDrawArray(GU_SPRITES, GU_TEXTURE_32BITF | GU_VERTEX_32BITF | GU_TRANSFORM_2D, 2, 0, c);
}
/* ---- pen: the stick moves a pointer over the DS's bottom screen, SELECT (which the game does not use) touches ---- */
static float pen_x = 215, pen_y = 152;      /* starts on the reserve item */
static int pen_down, pen_shown;             /* frames the pointer stays visible */
static float push(int stick) { float v = (float)(stick - 128) / 127; if (v > -0.25f && v < 0.25f) return 0; return v * (v < 0 ? -v : v) * 5; }
static void pen(const SceCtrlData *pad) {
    float dx = push(pad->Lx), dy = push(pad->Ly);
    pen_x += dx; pen_y += dy; pen_down = (pad->Buttons & PSP_CTRL_SELECT) != 0;
    if (pen_x < 4) pen_x = 4; else if (pen_x > 251) pen_x = 251;        /* the pointer must not leave marks beside the screen */
    if (pen_y < 4) pen_y = 4; else if (pen_y > 187) pen_y = 187;
    if (dx != 0 || dy != 0 || pen_down) pen_shown = 120; else if (pen_shown) pen_shown--;
}
static void pointer(float x, float y, float scale) {
    typedef struct { u32 color; float x, y, z; } Corner;
    Corner *c = sceGuGetMemory(4 * sizeof *c);
    x += pen_x * scale; y += pen_y * scale;
    for (int i = 0; i < 4; i++) { float d = (i < 2 ? 4 : 3) * (i & 1 ? 1 : -1); c[i] = (Corner){i < 2 ? 0xFF000000 : pen_down ? 0xFF0000FF : 0xFFFFFFFF, x + d, y + d, 0}; }
    sceGuDisable(GU_TEXTURE_2D);
    sceGuDrawArray(GU_SPRITES, GU_COLOR_8888 | GU_VERTEX_32BITF | GU_TRANSFORM_2D, 4, 0, c);
}
/* The 3D painter leaves the chip in another state. */
static void screen_state(void) {
    sceGuOffset(2048 - 240, 2048 - 136); sceGuViewport(2048, 2048, 480, 272); sceGuScissor(0, 0, 480, 272); sceGuEnable(GU_SCISSOR_TEST);
    sceGuDisable(GU_DEPTH_TEST); sceGuDisable(GU_STENCIL_TEST); sceGuDisable(GU_ALPHA_TEST); sceGuDisable(GU_BLEND); sceGuDepthMask(1);
    sceGuEnable(GU_TEXTURE_2D); sceGuTexMode(GU_PSM_5551, 0, 0, 0); sceGuTexFunc(GU_TFX_REPLACE, GU_TCC_RGB); sceGuTexWrap(GU_CLAMP, GU_CLAMP);
}
int win_open(void) {
    pspFpuSetEnable(0);                     /* no traps on division by zero */
    scePowerSetClockFrequency(333, 333, 166);
    sceKernelStartThread(sceKernelCreateThread("callbacks", callback_thread, 0x11, 0xFA0, 0, 0), 0, 0);
    sceKernelStartThread(sceKernelCreateThread("sound", sound_thread, 0x12, 0x2000, PSP_THREAD_ATTR_USER | PSP_THREAD_ATTR_VFPU, 0), 0, 0);
    sceCtrlSetSamplingCycle(0); sceCtrlSetSamplingMode(PSP_CTRL_MODE_ANALOG);
    sceGuInit();
    sceGuStart(GU_DIRECT, list);
    sceGuDrawBuffer(GU_PSM_8888, (void *)0, 512);
    sceGuDispBuffer(480, 272, (void *)0x88000, 512);
    screen_state(); sceGuFinish(); sceGuSync(0, 0);
    sceDisplayWaitVblankStart(); sceGuDisplay(GU_TRUE);
    printf("free memory after start: %u KB\n", (unsigned)sceKernelTotalFreeMemSize() / 1024);
    return 1;
}
int win_frame(void) {
    static const u32 key[12] = {PSP_CTRL_CIRCLE, PSP_CTRL_CROSS, 0, PSP_CTRL_START, PSP_CTRL_RIGHT, PSP_CTRL_LEFT, PSP_CTRL_UP, PSP_CTRL_DOWN, PSP_CTRL_RTRIGGER, PSP_CTRL_LTRIGGER, PSP_CTRL_TRIANGLE, PSP_CTRL_SQUARE};
    static u32 last, work, frames, shown, worst, dirty, due, began, skipped, next_late;
    if (quit) return 0;
    /* The game's own view, which moves to the bottom screen underground, is the large one. Two minigames swap
       the screens every frame to show 3D on both: only a swap that lasts counts. */
    static int main_top = 1, since; int now_top = IO16(0x304) >> 15;
    since = now_top == main_top ? 0 : since + 1; if (since == 4) { main_top = now_top; since = 0; }
    if (frame < draw_from) { last = due = began = now_us(); return 1; }     /* a test run on its way to the scene */
    u32 busy = now_us() - last;
    if (last) { work += busy; if (busy > worst) worst = busy; }
    play();
    if (!ppu_skip) {
        shown++;
        sceKernelDcacheWritebackRange(screen, sizeof screen);
        sceGuStart(GU_DIRECT, list);
        screen_state();
        if (dirty < 2) { dirty++; sceGuClearColor(0); sceGuClear(GU_COLOR_BUFFER_BIT); }
        sceGuTexFilter(GU_NEAREST, GU_NEAREST); picture(!main_top, 0, 40, 256, 192);
        sceGuTexFilter(GU_LINEAR, GU_LINEAR); picture(main_top, 256, 52, 224, 168);
        if (pen_shown) { if (main_top) pointer(256, 52, 0.875f); else pointer(0, 40, 1); }
        sceGuFinish(); sceGuSync(0, 0);
        sceGuSwapBuffers();
    }
    /* Keep the game's own pace, 59.83 frames a second: wait when early, leave out up to two pictures when late.
       It is settled one frame ahead, so that the 3D models of that picture need not be worked out either;
       that is only safe while the game sends new models every frame. */
    static u32 swaps, steady;
    steady = gx_swaps - swaps == 1 ? steady + 1 : 0; swaps = gx_swaps;
    late = next_late;
    due += 16715;
    s32 ahead = (s32)(due - now_us());
    if (ahead > 0) { sceKernelDelayThread((u32)ahead); skipped = 0; next_late = 0; }
    else { next_late = ahead < -4000 && skipped < 2; skipped = next_late ? skipped + 1 : 0; if (ahead < -100000) due = now_us(); }
    gx_drop = next_late && steady > 4;
    SceCtrlData pad; sceCtrlPeekBufferPositive(&pad, 1);
    u32 b = 0;
    for (int i = 0; i < 12; i++) if (pad.Buttons & key[i]) b |= 1u << i;
    pen(&pad);
    if (!input_script || !*input_script) input_set(b, pen_down, (int)pen_x, (int)pen_y);
    if (++frames == 60) {
        u32 t = now_us();
        printf("[%u] %u us per frame, worst %u: 3D %u, 2D %u, sound %u, models %u, game %u; speed %u%%, %u pictures of 60\n", frame, work / 60, worst, prof[0] / 60, prof[1] / 60, prof[2] / 60, prof[3] / 60, (work - prof[0] - prof[1] - prof[2] - prof[3]) / 60, 60 * 1671500 / (t - began), shown);
        frames = work = worst = shown = prof[0] = prof[1] = prof[2] = prof[3] = 0; began = t;
    }
    last = now_us();
    return 1;
}
