/* Test helper: save the whole state of the PC version at one frame and start later runs from it.
   Linked first and last around the runtime objects, so that the two pairs of marks enclose all their variables.
   STATE_SAVE="frame file" or STATE_LOAD=file, then LEVEL=H08_2 picks the level. Also reports graphics features the painters lack. */
#include <stdlib.h>
#include <string.h>
#include "nds.h"
#ifdef FIRST
char state_b0[64] = {0}, state_d0[64] = {1};
#else
char state_b1[64] = {0}, state_d1[64] = {1};
extern char state_b0[], state_d0[];
void __real_input_frame(void);
extern const char *input_script;
static int moved(FILE *f, int load) {
    char *a[2] = {state_b0, state_d0}, *b[2] = {state_b1, state_d1}; int ok = 1;
    for (int i = 0; i < 2; i++) { size_t n = (size_t)(b[i] - a[i]); ok &= (load ? fread(a[i], 1, n, f) : fwrite(a[i], 1, n, f)) == n; }
    return ok;
}
static void report(void) {
    static u32 told; u32 now = gx_seen & 0x78, d3 = IO16(0x60);
    if (gx_seen & 4) now |= 4;
    if (IO32(0) >> 3 & 1) now |= (d3 >> 5 & 1) << 8 | (d3 >> 7 & 1) << 9 | (d3 >> 2 & 1) << 10 | (d3 >> 14 & 1) << 11;
    if (IO32(0x64) >> 31) now |= 1 << 12;
    for (int e = 0; e < 2; e++) {
        u32 r = e * 0x1000, disp = IO32(r);
        if ((disp & 7) == 6) now |= 1 << 13;
        for (int n = 0; n < 4; n++) if (disp >> (8 + n) & 1 && IO16(r + 8 + 2 * n) >> 6 & 1 && IO16(r + 0x4C) & 0xFF) now |= 1 << 14;
        if (disp >> 12 & 1 && IO16(r + 0x4C) >> 8) now |= 1 << 15;
    }
    static const char *name[16] = {"", "", "toon", "shadow", "equal depth", "polygon fog", "wireframe", "", "outline", "fog", "alpha test", "clear image", "capture", "large bitmap", "background mosaic", "sprite mosaic"};
    for (int i = 2; i < 16; i++) if ((now & ~told) >> i & 1) printf("FEATURE [%u] %s\n", frame, name[i]);
    told |= now;
}
/* LEVEL=H08_2: when the map starts a level, make it world 8, level 8, area 2 instead. */
void __real_arm9_0200696c(CPU *c, u32 a);
void __wrap_arm9_0200696c(CPU *c, u32 a) {
    if (a == 0x200696C) {
        const char *l = getenv("LEVEL");
        printf("[%u] level %u-%u area %u\n", frame, c->r[2] + 1, c->r[3] + 1, rd32a(c->r[13]));
        static int used;
        if (l && !used++) { c->r[2] = (u32)(l[0] - 'A'); c->r[3] = (u32)atoi(l + 1) - 1; wr32(c->r[13], (u32)atoi(l + 4) - 1); }
    }
    __real_arm9_0200696c(c, a);
}
void __wrap_input_frame(void) {
    static char *load, *save; static u32 at, done, asked;
    if (!asked) { asked = 1; load = getenv("STATE_LOAD"); save = getenv("STATE_SAVE"); }
    if (load && !done && frame > 100 && halted) {
        const char *keys = input_script; u32 from = draw_from;
        FILE *f = fopen(load, "rb"); if (!f || !moved(f, 1)) { printf("cannot load the state\n"); exit(2); } fclose(f);
        done = 1; input_script = keys; draw_from = from; if (!rom_open(getenv("ROM"))) exit(2);
        printf("[%u] state loaded\n", frame);
    }
    if (save && !done) { char name[260]; if (sscanf(save, "%u %259[^\n]", &at, name) == 2 && frame >= at && halted) { FILE *f = fopen(name, "wb"); if (!f || !moved(f, 0)) exit(2); fclose(f); printf("[%u] state saved\n", frame); exit(0); } }
    if (getenv("ITEM") && frame == 8600) wr8(0x0208B32C, (u32)atoi(getenv("ITEM")));      /* the reserve item */
    if (getenv("PROBE") && frame >= draw_from) {
        static u32 a[4]; u32 b[4] = {IO32(0x64), IO32(0x358) ^ IO16(0x35C) << 1, IO16(0x60), IO32(0) >> 16 & 3};
        if (memcmp(a, b, sizeof a)) { printf("PROBE [%u] bank A %02x capture %08x display %08x fog colour %08x offset %04x control %04x table", frame, io[0x240], b[0], IO32(0), IO32(0x358), IO16(0x35C), b[2]); for (int i = 0; i < 32; i += 3) printf(" %d", io[0x360 + i]); printf(" seen %x\n", gx_seen); memcpy(a, b, sizeof a); }
    }
    if (frame >= draw_from) report();
    { static char *d; static int asked2; if (!asked2) { asked2 = 1; d = getenv("DROP"); } if (d && frame > 2905) gx_drop = ((frame ^ (u32)atoi(d)) & 1) == 0; }   /* DROP=2: leave out the 3D of every other frame, as a late PSP does; the pictures must not change */
    __real_input_frame();
}
#endif
