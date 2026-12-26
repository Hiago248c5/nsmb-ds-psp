#ifndef NDS_H
#define NDS_H
#include <stdio.h>
#include "dispatch.h"
extern u8 io[0x2000], pal[0x800], oam[0x800], vram[0xA4000], itcm[0x8000], rom_head[0x200];
int rom_open(const char *name);
u32 rom_word(u32 offset);
extern u16 screen[2][192][256];
extern int gx_drop;                         /* polygons sent now belong to a picture that will be left out */
extern int ppu_skip, late;                  /* late: the machine cannot keep up, leave out the next picture */
extern u32 vram_stamp[0xA4], pal_stamp[2], oam_stamp[2], vram_clock, touched;    /* when each 4 KB of video memory, and each engine's palette and sprites, were last written; touched: any of them */
typedef struct { s16 from, to; u8 soft, solid; } Row; extern Row gx_row[192];       /* 3D line: where it has pixels, whether any is see-through, whether it covers the whole line */
extern u16 gx_flat[192][256];               /* the colours of a solid line; its gx_pixels are ready only after gx_expand */
void gx_expand(int line);
void gx_finish(void);
extern u32 gx_seen;                         /* 3D features met so far: bits 0-3 polygon kinds, 4 equal depth, 5 fog, 6 line */
extern u32 draw_from;                       /* tests: first frame that is drawn */
extern u32 rom_size, frame, halted, gx_words, gx_swaps;
#define IO32(a) P32(io + ((a) & 0x1FFF))
#define IO16(a) P16(io + ((a) & 0x1FFF))
void raise_irq(u32 bits);
void check_irq(void);
extern s32 spared;                          /* time left on this scanline when an interrupt cut in */
void next_scanline(void);
void arm7_receive(u32 word);
void arm7_send(u32 tag, u32 data);
void arm7_boot(void);
extern int reset_wanted;                    /* the game asked for a restart of the console */
void hw_reset(void);
void sound_reset(void);
void arm7_vblank(void);
int arm7_backlog(void);
extern u32 gx_pixels[192][256];
void gx_map(const u8 *cnt, const u32 *off);
void gx_write(u32 offset, u32 word);
void gx_queue(const u32 *w, u32 n);         /* many words for the command queue */
u32 gx_read(u32 offset);
void gx_render(void);
extern s16 sound_out[600][2]; extern int sound_count, sound_log;
void sound_frame(void);
void sound_commands(u32 list);
void ppu_line(int line);
void ppu_map(const u8 *cnt, const u32 *off, const u32 *map, const u32 *len);
void ppu_ref_written(int engine, int bg, int y);
extern const char *input_script;
void input_set(u32 buttons, int down, int x, int y);
void input_frame(void);
void write_bmp(const char *name);
int win_open(void);
int win_frame(void);
void die(const char *why, u32 a);
extern CPU cpu;
#ifdef __psp__
#define SOUND_RATE 32000                    /* the closest rate the PSP can play */
extern u32 prof[4]; u32 now_us(void);
#define TIMED(i, call) do { u32 t_ = now_us(); call; prof[i] += now_us() - t_; } while (0)
#else
#define SOUND_RATE 32768
#define TIMED(i, call) call
#endif
#endif
