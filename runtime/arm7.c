/* Stand-in for the ARM7 program: answers the SDK's interprocessor messages. */
#include <string.h>
#include "nds.h"

void arm7_boot(void) {
    memcpy(main_ram + 0x3FFE00, rom_head, 0x170);                    /* cartridge header copy */
    P32(main_ram + 0x3FF800) = P32(main_ram + 0x3FFC00) = 0x1FC2;      /* chip id */
    P16(main_ram + 0x3FFC40) = 1;                               /* booted from card */
    P32(main_ram + 0x3FFF8C) = 0xFFFFFFFF;                      /* every ARM7 message handler is ready */
    u8 *u = main_ram + 0x3FFC80;                                /* owner settings: English, touch calibration */
    u[0] = 5; u[3] = 1; u[4] = 1; u[6] = 'P'; u[0x1A] = 1;
    P16(u + 0x5E) = 0xFF0; P16(u + 0x60) = 0xBF0; u[0x62] = 0xFF; u[0x63] = 0xBF;      /* pen: 16 units per pixel */
    P16(u + 0x64) = 1;
}
int reset_wanted;
static u32 pen_samples;      /* pen readings per frame the game asked for */
void arm7_vblank(void) {
    P32(main_ram + 0x3FFC3C)++;
    TIMED(2, sound_frame());
    for (u32 i = 0; i < pen_samples && arm7_backlog() < 16; i++) arm7_send(6, 0x3009000);
}
static const char save_name[] = "nsmb.sav";

#define ERR 0x20    /* the flag bit next to the tag */

/* Card service: ARM9 sends 0 then the address of its command block, then request numbers. */
static u8 save[0x2000];
static void card(u32 data) {
    static u32 cmd, want_block;
    if (want_block) { cmd = data; want_block = 0; memset(save, 0xFF, sizeof save);
        FILE *f = fopen(save_name, "rb"); if (f) { if (fread(save, 1, sizeof save, f) != sizeof save) printf("short save file\n"); fclose(f); } }
    else if (!data) { want_block = 1; return; }
    u32 src = rd32(cmd + 12), dst = rd32(cmd + 16), n = rd32(cmd + 20), result = 0;
    static u32 shown;
    if (data < 32 && shown++ < 3) printf("[%u] card request %u src=%x dst=%x len=%x\n", frame, data, src, dst, n);
    if (data == 6) {
        if (src >= sizeof save || n > sizeof save - src) result = 1;
        else for (u32 i = 0; i < n; i++) wr8(dst + i, save[src + i]);
    } else if (data >= 7 && data <= 9) {       /* write, program, verify: src is memory, dst is the save */
        if (dst >= sizeof save || n > sizeof save - dst) result = 1;
        else for (u32 i = 0; i < n; i++) { if (data != 9) save[dst + i] = (u8)rd8(src + i); else if (save[dst + i] != rd8(src + i)) result = 1; }
    }
    if ((data == 7 || data == 8) && !result) {
        FILE *f = fopen(save_name, "wb");
        if (!f || fwrite(save, 1, sizeof save, f) != sizeof save) { printf("cannot write %s\n", save_name); result = 1; }
        if (f && fclose(f)) result = 1;
    }
    wr32(cmd, result);
    arm7_send(11 | ERR, 1);
}

/* Touch, power and microphone share one format: words numbered from a start bit to an end bit. */
static void spi_device(u32 tag, u32 data) {
    static u32 first[32];
    if (data & 0x2000000) first[tag] = data;
    if (tag == 6 && data & 0x1000000) {
        u32 cmd = first[tag] >> 8 & 0x7F;
        if (cmd == 1) pen_samples = first[tag] & 0xFF; else if (cmd == 2) pen_samples = 0;
    }
    if (data & 0x1000000) arm7_send(tag, 0x3008000 | (first[tag] & 0x7F00));
}
static void clock_chip(u32 data) {
    static const u8 now[7] = {0x26, 0x12, 0x25, 5, 0x12, 0, 0};     /* fixed BCD date and time */
    memcpy(main_ram + 0x3FFDE8, now, sizeof now);
    arm7_send(5, 0x8000 | (data & 0x7F00));
}
void arm7_receive(u32 w) {
    static u32 count[32];
    u32 tag = w & 31, err = w >> 5 & 1, data = w >> 6;
    if (tag != 11 && tag != 7 && count[tag]++ < 12) printf("[%u] ARM9 to ARM7 tag %u%s data %07x\n", frame, tag, err ? " err" : "", data);
    switch (tag) {
    case 5: clock_chip(data); break;
    case 6: case 8: case 9: spi_device(tag, data); break;
    case 7: sound_commands(data); break;
    case 11: card(data); break;
    case 12: if ((data >> 8 & 0x7F) == 0x10) { pen_samples = 0; reset_wanted = 1; cpu.budget = 0; } break;     /* the game restarts itself to switch to and from the minigames */
    }
}
