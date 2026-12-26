/* Buttons and pen, from the window or from a script such as "300:A 310:- 320:B+RIGHT 400:T128,60 410:- 420:P" (P saves a picture). */
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "nds.h"

static const char *names[12] = {"A", "B", "SELECT", "START", "RIGHT", "LEFT", "UP", "DOWN", "R", "L", "X", "Y"};
static u32 held; static int pen_x, pen_y, pen_down;
const char *input_script;

void input_set(u32 buttons, int down, int x, int y) {
    held = buttons;
    pen_x = x < 0 ? 0 : x > 255 ? 255 : x; pen_y = y < 0 ? 0 : y > 191 ? 191 : y; pen_down = down;
}
static void script(void) {
    while (input_script && *input_script) {
        char *p; u32 at = strtoul(input_script, &p, 10);
        if (*p != ':') { printf("bad input script: %s\n", input_script); exit(2); }
        if (at > frame) return;
        char word[32]; int n = 0;
        for (p++; *p && *p != ' '; p++) if (n < 31) word[n++] = *p;
        word[n] = 0;
        while (*p == ' ') p++;
        input_script = p;
        int x, y; u32 b = 0;
        if (!strcmp(word, "P")) {
            char f[40]; sprintf(f, "build/shot%05u.bmp", frame); write_bmp(f);
            printf("[%u] picture, %.2f s\n", frame, clock() / (double)CLOCKS_PER_SEC); continue;
        }
        if (sscanf(word, "T%d,%d", &x, &y) == 2) { input_set(0, 1, x, y); continue; }
        for (char *t = strtok(word, "+"); t && strcmp(t, "-"); t = strtok(0, "+")) {
            int i = 0; while (i < 12 && strcmp(t, names[i])) i++;
            if (i == 12) { printf("unknown button %s\n", t); exit(2); }
            b |= 1u << i;
        }
        input_set(b, 0, 0, 0);
    }
}
/* Once per frame: put the state where the game reads it. */
void input_frame(void) {
    script();
    IO16(0x130) = 0x3FF & ~held;
    P16(main_ram + 0x3FFFA8) = 0x2C00 & ~(held & 0xC00);        /* X and Y; the lid is open */
    u32 t = pen_down ? (u32)pen_x << 4 | (u32)pen_y << 16 | 1u << 24 : 0;
    P16(main_ram + 0x3FFFAA) = (u16)t; P16(main_ram + 0x3FFFAC) = (u16)(t >> 16);
}
