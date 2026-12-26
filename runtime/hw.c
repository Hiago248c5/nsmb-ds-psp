/* Memory map and ARM9-side hardware. No picture or sound yet. */
#include <string.h>
#include "nds.h"

#define A __attribute__((aligned(64)))
u8 main_ram[0x400000] A, itcm[0x8000] A, wram[0x8000] A, io[0x2000] A, pal[0x800] A, oam[0x800] A, vram[0xA4000] A, rom_head[0x200] A;
u32 vram_stamp[0xA4], pal_stamp[2], oam_stamp[2], vram_clock = 1, touched;
u32 rom_size, frame, halted, gx_words, gx_swaps;
static u32 line;

static const u32 bank_off[9] = {0, 0x20000, 0x40000, 0x60000, 0x80000, 0x90000, 0x94000, 0x98000, 0xA0000};
static const u32 bank_len[9] = {0x20000, 0x20000, 0x20000, 0x20000, 0x10000, 0x4000, 0x4000, 0x8000, 0x4000};
static u32 bank_map[9];
static void map_bank(int i, u32 v) {
    u32 m = v & 7, o = v >> 3 & 3, a = 0;
    if (v & 0x80) {
        if (!m) a = 0x06800000 + bank_off[i];
        else if (i < 4) a = m == 1 ? 0x06000000 + 0x20000 * o : m == 2 && i < 2 ? 0x06400000 + 0x20000 * (o & 1) : m == 4 && i == 2 ? 0x06200000 : m == 4 && i == 3 ? 0x06600000 : 0;
        else if (i == 4) a = m == 1 ? 0x06000000 : m == 2 ? 0x06400000 : 0;
        else if (i < 7) a = m == 1 || m == 2 ? (m == 1 ? 0x06000000 : 0x06400000) + 0x4000 * (o & 1) + 0x10000 * (o >> 1) : 0;
        else if (i == 7) a = m == 1 ? 0x06200000 : 0;
        else a = m == 1 ? 0x06208000 : m == 2 ? 0x06600000 : 0;
    }
    static u8 cnt[9];
    bank_map[i] = a; cnt[i] = (u8)v;
    ppu_map(cnt, bank_off, bank_map, bank_len);
    gx_map(cnt, bank_off);
}
static u8 *vram_ptr(u32 a) {
    a &= 0x06FFFFFF;
    for (int i = 0; i < 9; i++) if (bank_map[i] && a - bank_map[i] < bank_len[i]) return vram + bank_off[i] + (a - bank_map[i]);
    return 0;
}
static u8 *plain(u32 a) {
    switch (a >> 24) {
    case 0: case 1: return a < 0x02000000 ? itcm + (a & 0x7FFF) : 0;
    case 2: return main_ram + (a & 0x3FFFFF);
    case 3: return wram + (a & 0x7FFF);
    case 5: return pal + (a & 0x7FF);
    case 6: return vram_ptr(a);
    case 7: return oam + (a & 0x7FF);
    }
    return 0;
}
static void log_once(const char *what, u32 a, u32 v) {
    static u32 seen[256]; static int n;
    for (int i = 0; i < n; i++) if (seen[i] == a) return;
    if (n < 256) { seen[n++] = a; printf("[%u] %s %08x = %x (pc~%08x lr=%08x)\n", frame, what, a, v, cpu.pc, cpu.r[14]); }
}

/* ---- timers: counted in scanlines (355 dots * 6 cycles) ---- */
static u32 timer_count[4], timer_frac[4];
static void run_timers(u32 cycles) {
    static const u8 sh[4] = {0, 6, 8, 10};
    u32 over = 0;
    for (int i = 0; i < 4; i++) {
        u32 ctl = IO16(0x102 + i * 4), add;
        if (!(ctl & 0x80)) { over = 0; continue; }
        if (i && ctl & 4) add = over;
        else { timer_frac[i] += cycles; add = timer_frac[i] >> sh[ctl & 3]; timer_frac[i] -= add << sh[ctl & 3]; }
        u32 reload = IO16(0x100 + i * 4), t = timer_count[i] + add;
        for (over = 0; t > 0xFFFF; over++) t = t - 0x10000 + reload;
        timer_count[i] = t;
        if (over && ctl & 0x40) raise_irq(8u << i);
    }
}

/* ---- DMA ---- */
/* The usual transfers in one go: main memory to the 3D queue or to video memory. */
static int dma_block(u32 s, u32 d, u32 bytes, int w, int dd) {
    u32 at = s & 0x3FFFFF, last = d + bytes - 1;
    if (!IS_MAIN(s) || !IS_MAIN(s + bytes - 1) || at + bytes > 0x400000 || (s | d) & (w - 1)) return 0;
    if (!dd && w == 4 && d >= 0x04000400 && d < 0x04000440) { TIMED(3, gx_queue((const u32 *)(main_ram + at), bytes / 4)); return 1; }
    if (dd != 1 || d >> 24 < 5 || d >> 24 > 7 || last >> 24 != d >> 24) return 0;
    u8 *p = plain(d);
    if (!p || plain(last) != p + bytes - 1) return 0;
    if (!memcmp(p, main_ram + at, bytes)) return 1;      /* the game often sends the same thing again */
    touched = vram_clock;
    if (d >> 24 == 6) for (u32 k = (u32)(p - vram) >> 12; k <= (u32)(p - vram + bytes - 1) >> 12; k++) vram_stamp[k] = vram_clock;
    else { u32 *stamp = d >> 24 == 5 ? pal_stamp : oam_stamp; stamp[d >> 10 & 1] = stamp[last >> 10 & 1] = vram_clock; }
    memcpy(p, main_ram + at, bytes);
    return 1;
}
static void dma_run(int i) {
    u32 b = 0xB0 + i * 12, ctl = IO32(b + 8), n = ctl & 0x1FFFFF, s = IO32(b), d = IO32(b + 4), w = ctl >> 26 & 1 ? 4 : 2;
    static const s8 dir[4] = {1, -1, 0, 1};
    int sd = dir[ctl >> 23 & 3], dd = dir[ctl >> 21 & 3];
    if (!n) n = 0x200000;
    if (sd == 1 && dma_block(s, d, n * w, (int)w, dd)) { s += n * w; d += n * w * dd; n = 0; }
    for (; n; n--, s += sd * w, d += dd * w) { if (w == 4) wr32(d, rd32a(s)); else wr16(d, rd16(s)); }
    if (ctl >> 25 & 1 && (ctl >> 27 & 7) != 7) { IO32(b) = s; if ((ctl >> 21 & 3) != 3) IO32(b + 4) = d; }
    else IO32(b + 8) = ctl & 0x7FFFFFFF;
    if (ctl >> 30 & 1) raise_irq(0x100u << i);
}
static void dma_trigger(u32 mode) {
    for (int i = 0; i < 4; i++) { u32 ctl = IO32(0xB8 + i * 12); if (ctl >> 31 && (ctl >> 27 & 7) == mode) dma_run(i); }
}

/* ---- cartridge: the ROM file is read in pieces ---- */
static FILE *rom_file;
static u32 patch[64][2], patches;           /* tests: patch.txt replaces words of the ROM, to open any level (tools/level.py) */
u32 rom_word(u32 o) {
    static u8 piece[0x4000] A; static u32 at = 1;
    if ((o & ~0x3FFFu) != at) {
        at = o & ~0x3FFFu;
        u32 n = rom_size - at < sizeof piece ? rom_size - at : sizeof piece;
        if (fseek(rom_file, (long)at, SEEK_SET) || fread(piece, 1, n, rom_file) != n) die("cannot read the ROM file", o);
    }
    for (u32 i = 0; i < patches; i++) if (patch[i][0] == (o & ~3u)) return patch[i][1];
    return P32(piece + (o & 0x3FFC));
}
int rom_open(const char *name) {
    rom_file = fopen(name, "rb");
    if (!rom_file) { perror(name); return 0; }
    fseek(rom_file, 0, SEEK_END); rom_size = (u32)ftell(rom_file); rewind(rom_file);
    if (rom_size < 0x8000 || fread(rom_head, 1, sizeof rom_head, rom_file) != sizeof rom_head || memcmp(rom_head + 12, "A2DE", 4)) { printf("needs the USA ROM (A2DE)\n"); return 0; }
    patches = 0;
    FILE *f = fopen("patch.txt", "r");
    if (f) { unsigned a, v; while (patches < 64 && fscanf(f, "%x %x", &a, &v) == 2) { patch[patches][0] = a; patch[patches++][1] = v; } fclose(f); }
    return 1;
}
static u32 card_addr, card_left, card_kind;
static void card_start(u32 ctl) {
    u32 sz = ctl >> 24 & 7;
    card_left = sz == 0 ? 0 : sz == 7 ? 4 : 0x100u << sz;
    card_kind = io[0x1A8];
    card_addr = (u32)io[0x1A9] << 24 | io[0x1AA] << 16 | io[0x1AB] << 8 | io[0x1AC];
    if (card_kind == 0xB7 && card_addr < 0x8000) card_addr = 0x8000 + (card_addr & 0x1FF);
    IO32(0x1A4) = ctl | (card_left ? 0x80800000 : 0);
    if (!card_left) { IO32(0x1A4) = ctl & 0x7F7FFFFF; if (IO16(0x1A0) & 0x4000) raise_irq(1 << 19); return; }
    dma_trigger(5);
}
static u32 card_read(void) {
    if (!card_left) return 0xFFFFFFFF;
    u32 v = card_kind == 0xB8 ? 0x00001FC2 | 0x00000000 : card_kind == 0xB7 && card_addr + 4 <= rom_size ? rom_word(card_addr) : 0xFFFFFFFF;
    card_addr += 4; card_left -= 4;
    if (!card_left) { IO32(0x1A4) &= 0x7F7FFFFF; if (IO16(0x1A0) & 0x4000) raise_irq(1 << 19); }
    return v;
}

/* ---- divider and square root ---- */
static void divide(void) {
    s64 n, d, q, r; u32 m = io[0x280] & 3;
    n = m ? (s64)((u64)IO32(0x294) << 32 | IO32(0x290)) : (s32)IO32(0x290);
    d = m == 2 ? (s64)((u64)IO32(0x29C) << 32 | IO32(0x298)) : (s32)IO32(0x298);
    if (!d) { q = n < 0 ? 1 : -1; r = n; if (!m) q = (s64)((u64)q ^ 0xFFFFFFFF00000000ull); }
    else if (n == INT64_MIN && d == -1) { q = n; r = 0; }
    else { q = n / d; r = n % d; if (!m && (s32)IO32(0x290) == INT32_MIN && d == -1) q = 0x80000000ll; }
    IO32(0x2A0) = (u32)q; IO32(0x2A4) = (u32)((u64)q >> 32); IO32(0x2A8) = (u32)r; IO32(0x2AC) = (u32)((u64)r >> 32);
    IO16(0x280) = m | (!IO32(0x298) && !IO32(0x29C) ? 0x4000 : 0);
}
static void square_root(void) {
    u64 v = io[0x2B0] & 1 ? (u64)IO32(0x2BC) << 32 | IO32(0x2B8) : IO32(0x2B8), r = 0;
    for (int b = 31; b >= 0; b--) { u64 t = r | 1ull << b; if (t * t <= v) r = t; }
    IO32(0x2B4) = (u32)r; IO16(0x2B0) &= 1;
}

/* ---- interprocessor FIFO: the ARM7 side lives in arm7.c ---- */
static u32 fifo[64], f_head, f_tail, f_last, sync_step;
void arm7_send(u32 tag, u32 data) {
    if (f_tail - f_head >= 64) die("ARM7 to ARM9 FIFO overflow", tag);
    fifo[f_tail++ & 63] = data << 6 | tag;
    if (IO16(0x184) & 0x400) raise_irq(1 << 18);
}

int arm7_backlog(void) { return (int)(f_tail - f_head); }
s32 spared;
/* An interrupt that can be served now: back to the main loop, which gives the rest of the scanline to its handler. */
void check_irq(void) { if (cpu.budget > 0 && !(cpu.mode & 0x80) && IO32(0x208) & 1 && IO32(0x210) & IO32(0x214)) { spared = cpu.budget; cpu.budget = 0; } }
void raise_irq(u32 bits) { IO32(0x214) |= bits; check_irq(); }

void next_scanline(void) {
    if (++line == 263) line = 0;
    IO16(6) = line;
    if (line == 214) { ppu_skip = frame + 1 < draw_from || late; if (!ppu_skip) TIMED(0, gx_render()); }
    if (line == 0) TIMED(0, gx_finish());
    if (line < 192) TIMED(1, ppu_line(line));
    u32 st = IO16(4) & ~7u, match = st >> 8 | (st & 0x80) << 1;
    if (line >= 192 && line < 262) st |= 1;
    if (line == match) { st |= 4; if (st & 0x20) raise_irq(4); }
    IO16(4) = st; IO16(0x1004) = (IO16(0x1004) & ~7u) | (st & 7);
    if (line == 192) { frame++; input_frame(); arm7_vblank(); if (st & 8) raise_irq(1); dma_trigger(1); }
    if (st & 0x10) raise_irq(2);
    if (line < 192) dma_trigger(2);
    run_timers(2130);
    vram_clock++;
}

/* As after switching on, except for the parameter that the game leaves for itself. */
void hw_reset(void) {
    u8 *keep = main_ram + 0x3FFC20; u32 param = P32(keep);
    memset(main_ram, 0, sizeof main_ram); memset(itcm, 0, sizeof itcm); memset(wram, 0, sizeof wram); memset(io, 0, sizeof io);
    P32(keep) = param;
    for (int i = 0; i < 9; i++) map_bank(i, 0);
    for (int e = 0; e < 2; e++) for (int n = 0; n < 2; n++) for (int y = 0; y < 2; y++) ppu_ref_written(e, n, y);
    memset(timer_count, 0, sizeof timer_count); memset(timer_frac, 0, sizeof timer_frac);
    f_head = f_tail = f_last = sync_step = card_left = halted = 0;
}

static u32 io_read(u32 a) {     /* aligned word */
    switch (a & 0xFFFFFF) {
    case 0x100: case 0x104: case 0x108: case 0x10C: { int i = a >> 2 & 3; return timer_count[i] | (u32)IO16(a + 2) << 16; }
    case 0x130: return IO32(0x130);
    case 0x180: return (IO32(0x180) & 0x4F00) | (sync_step < 8 ? sync_step : 0);   /* ARM7 side counts up, then 0 = ready */
    case 0x184: return (IO32(0x184) & 0x8404) | 1 | (f_head == f_tail ? 0x100 : 0);
    case 0x600: return (IO32(0x600) & 0xC0000000) | gx_read(0x600);
    case 0x100000: if (f_head != f_tail) { f_last = fifo[f_head++ & 63]; if (f_head != f_tail && IO16(0x184) & 0x400) raise_irq(1 << 18); } return f_last;
    case 0x100010: return card_read();
    }
    if ((a & 0xFFFFFF) > 0x600 && (a & 0xFFFFFF) < 0x700) return gx_read(a & 0xFFFFFF);
    if ((a & 0xFFFFFF) >= 0x2000) { log_once("unknown IO read", a, 0); return 0; }
    return IO32(a);
}
u32 slow_read(u32 a, int size) {
    if (a >> 24 == 1) { u8 *p = itcm + (a & 0x7FFF); return size == 4 ? P32(p) : size == 2 ? P16(p) : *p; }
    if (a >> 24 == 4) { u32 v = io_read(a & ~3u) >> (a & 3) * 8; return size == 4 ? v : size == 2 ? v & 0xFFFF : v & 0xFF; }
    u8 *p = plain(a);
    if (p) return size == 4 ? P32(p) : size == 2 ? P16(p) : *p;
    if (a >> 24 != 6 && a >> 24 != 8 && a >> 24 != 9 && a >> 24 != 10) log_once("unmapped read", a, 0);
    return a >> 24 == 6 ? 0 : 0xFFFFFFFFu >> (32 - 8 * size);
}
/* The 3D queue is always empty here, so its interrupt stays requested while GXSTAT asks for one. */
static void gx_irq(void) { u32 m = IO32(0x600) >> 30; if (IO32(0x210) >> 21 & 1 && (m == 1 || m == 2)) raise_irq(1 << 21); }
static void io_write(u32 a, u32 v, int size) {
    u32 o = a & 0xFFFFFF;
    if (o >= 0x2000) { log_once("unknown IO write", a, v); return; }
    if (o >= 0x214 && o < 0x218) { IO32(0x214) &= ~(v << (o & 3) * 8); gx_irq(); return; }
    if (o == 0x188) { arm7_receive(v); return; }
    if (o >= 0x400 && o < 0x600) { gx_write(o, v); return; }
    u32 old_dma = o >= 0xB0 && o < 0xE0 ? IO32(0xB8 + (o - 0xB0) / 12 * 12) : 0, st = IO16(4);
    if (size == 4) P32(io + o) = v; else if (size == 2) P16(io + o) = (u16)v; else io[o] = (u8)v;
    if ((o & 0xFFF) < 0x40 && (o & 0xFFF) + size > 0x28) for (int e = 0; e < 2; e++) for (int n = 0; n < 2; n++) for (int y = 0; y < 2; y++) {
        u32 q = (e ? 0x1028 : 0x28) + n * 16 + y * 4;
        if (o < q + 4 && o + size > q) ppu_ref_written(e, n, y);
    }
    if (o >= 4 && o < 8) IO16(4) = (IO16(4) & ~7u) | (st & 7), IO16(6) = line;
    if (o >= 0xB0 && o < 0xE0) {
        int i = (o - 0xB0) / 12; u32 ctl = IO32(0xB8 + i * 12), mode = ctl >> 27 & 7;
        if (ctl >> 31 && !(old_dma >> 31) && (mode == 0 || mode == 7 || (mode == 5 && card_left))) dma_run(i);
    } else if (o >= 0x100 && o < 0x110) {
        int i = o >> 2 & 3;
        if (((o & 3) == 2 || size == 4) && IO16(0x102 + i * 4) & 0x80) { timer_count[i] = IO16(0x100 + i * 4); timer_frac[i] = 0; }
    } else if (o == 0x180) sync_step++;
    else if (o == 0x184 || o == 0x185) { if (IO16(0x184) & 0x400 && f_head != f_tail) raise_irq(1 << 18); }
    else if (o <= 0x1A7 && o + size > 0x1A7) { if (io[0x1A7] & 0x80) card_start(IO32(0x1A4)); }
    else if (o >= 0x208 && o < 0x214) { gx_irq(); check_irq(); }
    else if (o >= 0x600 && o < 0x604) gx_irq();
    else if (o >= 0x240 && o < 0x24A) { for (u32 k = o; k < o + size; k++) if (k != 0x247 && k < 0x24A) map_bank(k > 0x247 ? k - 0x241 : k - 0x240, io[k]); }
    else if (o >= 0x280 && o < 0x2A0) divide();
    else if (o >= 0x2B0 && o < 0x2C0) square_root();
}
void slow_write(u32 a, u32 v, int size) {
    if (a - 0x04000400u < 0x40) { gx_queue(&v, 1); return; }        /* by far the most frequent */
    if (a >> 24 == 4) { io_write(a, v, size); return; }
    u8 *p = plain(a);
    if (!p) { if (a >> 24 != 6) log_once("unmapped write", a, v); return; }
    if (size == 1 && a >> 24 >= 5) return;      /* byte writes to video memory are ignored */
    if (a >> 24 >= 5 && (size == 4 ? P32(p) : P16(p)) == v) return;
    if (a >> 24 >= 5) touched = vram_clock;
    if (a >> 24 == 6) vram_stamp[(p - vram) >> 12] = vram_clock; else if (a >> 24 == 5) pal_stamp[a >> 10 & 1] = vram_clock; else if (a >> 24 == 7) oam_stamp[a >> 10 & 1] = vram_clock;
    if (size == 4) P32(p) = v; else if (size == 2) P16(p) = (u16)v; else *p = (u8)v;
}
/* The calls behind INLINE_MEM. */
u32 far8(u32 a) { return rd8(a); }
u32 far16(u32 a) { return rd16(a); }
u32 far32(u32 a) { return rd32(a); }
void farw8(u32 a, u32 v) { wr8(a, v); }
void farw16(u32 a, u32 v) { wr16(a, v); }
void farw32(u32 a, u32 v) { wr32(a, v); }

/* The library's "copy words to one register" (r0 from, r1 to, r2 bytes) when it feeds the 3D queue. */
int send_words(CPU *c) {
    u32 *r = c->r, n = r[2], at = r[0] & 0x3FFFFF;
    if (r[1] - 0x04000400u >= 0x40 || (s32)n <= 0 || (n | r[0]) & 3 || !IS_MAIN(r[0]) || at + n > 0x400000) return 0;
    gx_queue((const u32 *)(main_ram + at), n / 4);
    r[2] = P32(main_ram + at + n - 4); r[0] += n; r[12] = r[0];
    c->budget -= (s32)n / 4;                    /* what its loop would have used */
    c->pc = r[14] & 1 ? r[14] : r[14] & ~3u;
    return 1;
}
