/* The simple 2D painter, kept to check runtime/ppu.c: see tests/test_ppu.sh. Engine A's 3D layer comes from gx.c.
   shortcut: no mosaic and no display capture; add them if a scene looks wrong without them. */
#include <string.h>
#include "nds.h"
#ifdef __psp__
#define RED_SHIFT(s) (8 * (s))
#else
#define RED_SHIFT(s) (16 - 8 * (s))
#endif

static u16 slow_screen[2][192][256];
static u8 blank[0x4000];
static u8 *bg_page[2][32], *obj_page[2][32];        /* 16 KB pages */
static u8 *bg_ext[2][4], *obj_ext[2];               /* extended palettes: 8 KB slots */
static s32 ref[2][2][2];                            /* running affine origin: engine, BG2/3, x/y */

/* Called whenever a VRAM bank is remapped. */
void slow_ppu_map(const u8 *cnt, const u32 *off, const u32 *map, const u32 *len) {
    for (int i = 0; i < 32; i++) bg_page[0][i] = bg_page[1][i] = obj_page[0][i] = obj_page[1][i] = blank;
    for (int i = 0; i < 4; i++) bg_ext[0][i] = bg_ext[1][i] = blank;
    obj_ext[0] = obj_ext[1] = blank;
    for (int i = 0; i < 9; i++) {
        u8 *p = vram + off[i];
        for (u32 o = 0; map[i] && map[i] < 0x06800000 && o < len[i]; o += 0x4000) {
            u32 a = map[i] + o - 0x06000000, n = (a & 0x1FFFFF) >> 14;
            if (n < 32) (a & 0x400000 ? obj_page : bg_page)[a >> 21 & 1][n] = p + o;
        }
        if (!(cnt[i] & 0x80)) continue;
        int m = cnt[i] & 7, s = cnt[i] >> 3 & 1;
        if (i == 4 && m == 4) for (int k = 0; k < 4; k++) bg_ext[0][k] = p + 0x2000 * k;
        if ((i == 5 || i == 6) && m == 4) { bg_ext[0][2 * s] = p; bg_ext[0][2 * s + 1] = p + 0x2000; }
        if ((i == 5 || i == 6) && m == 5) obj_ext[0] = p;
        if (i == 7 && m == 2) for (int k = 0; k < 4; k++) bg_ext[1][k] = p + 0x2000 * k;
        if (i == 8 && m == 3) obj_ext[1] = p;
    }
}

static s32 origin(int e, int n, int y) { u32 v = IO32((e ? 0x1028 : 0x28) + n * 16 + y * 4); return (s32)(v << 4) >> 4; }
void slow_ppu_ref_written(int e, int n, int y) { ref[e][n][y] = origin(e, n, y); }

typedef struct { u16 color[256]; u8 prio[256], semi[256], window[256]; } Sprites;      /* color bit 15: opaque */
static u8 rd(u8 **page, u32 a) { return page[a >> 14 & 31][a & 0x3FFF]; }
static u16 rd2(u8 **page, u32 a) { return P16(page[a >> 14 & 31] + (a & 0x3FFE)); }

static void sprites(int e, int line, u32 disp, Sprites *o) {
    static const u8 W[3][4] = {{8, 16, 32, 64}, {16, 32, 32, 64}, {8, 8, 16, 32}}, H[3][4] = {{8, 16, 32, 64}, {8, 8, 16, 32}, {16, 32, 32, 64}};
    const u8 *oa = oam + e * 0x400;
    const u16 *pl = (const u16 *)(pal + e * 0x400 + 0x200);
    memset(o, 0, sizeof *o);
    memset(o->prio, 4, 256);
    if (!(disp >> 12 & 1)) return;
    for (int i = 0; i < 128; i++) {
        u32 a0 = P16(oa + i * 8), a1 = P16(oa + i * 8 + 2), a2 = P16(oa + i * 8 + 4);
        int affine = a0 >> 8 & 1, mode = a0 >> 10 & 3, shape = a0 >> 14;
        if ((!affine && a0 >> 9 & 1) || shape == 3) continue;
        int w = W[shape][a1 >> 14], h = H[shape][a1 >> 14], twice = affine && a0 >> 9 & 1;
        int bw = w << twice, bh = h << twice, x0 = (int)(a1 & 511), y = (line - (int)(a0 & 255)) & 255, pr = a2 >> 10 & 3;
        if (y >= bh) continue;
        if (x0 >= 256) x0 -= 512;
        s32 pa = 256, pb = 0, pc = 0, pd = 256;
        if (affine) {
            const u8 *m = oa + (a1 >> 9 & 31) * 32;
            pa = (s16)P16(m + 6); pb = (s16)P16(m + 14); pc = (s16)P16(m + 22); pd = (s16)P16(m + 30);
        }
        int one_d = disp >> 4 & 1, c8 = a0 >> 13 & 1;
        u32 base = (a2 & 1023) * (one_d ? 32u << (disp >> 20 & 3) : 32);
        for (int x = 0; x < bw; x++) {
            int sx = x0 + x, u, v;
            if (sx < 0 || sx > 255) continue;
            if (affine) {
                int dx = x - bw / 2, dy = y - bh / 2;
                u = ((pa * dx + pb * dy) >> 8) + w / 2; v = ((pc * dx + pd * dy) >> 8) + h / 2;
                if (u < 0 || v < 0 || u >= w || v >= h) continue;
            } else { u = a1 >> 12 & 1 ? w - 1 - x : x; v = a1 >> 13 & 1 ? h - 1 - y : y; }
            u32 c, col;
            if (mode == 3) {                        /* bitmap sprite */
                u32 a = disp >> 6 & 1 ? (a2 & 1023) * (128u << (disp >> 22 & 1)) + (v * w + u) * 2
                      : disp >> 5 & 1 ? ((a2 & 31) * 16 + (a2 & 0x3E0) * 128) + v * 512 + u * 2 : ((a2 & 15) * 16 + (a2 & 0x3F0) * 128) + v * 256 + u * 2;
                col = rd2(obj_page[e], a);
                if (!(col >> 15)) continue;
            } else {
                int tile = one_d ? (v >> 3) * (w >> 3) + (u >> 3) : 0;
                if (c8) c = rd(obj_page[e], base + (one_d ? tile * 64 : (v >> 3) * 1024 + (u >> 3) * 64) + (v & 7) * 8 + (u & 7));
                else c = rd(obj_page[e], base + (one_d ? tile * 32 : (v >> 3) * 1024 + (u >> 3) * 32) + (v & 7) * 4 + (u & 7) / 2) >> 4 * (u & 1) & 15;
                if (!c) continue;
                if (mode == 2) { o->window[sx] = 1; continue; }
                col = c8 ? disp >> 31 ? P16(obj_ext[e] + (a2 >> 12) * 512 + c * 2) : pl[c] : pl[(a2 >> 12) * 16 + c];
            }
            if (pr < o->prio[sx]) { o->prio[sx] = (u8)pr; o->color[sx] = (u16)(col | 0x8000); o->semi[sx] = mode == 3 ? 2 : mode == 1; }
        }
    }
}

/* Fill out[] with one background line; bit 15 marks opaque pixels. */
static void background(int e, int n, int line, u32 disp, u16 *out) {
    u32 r = e ? 0x1000 : 0, ctl = IO16(r + 8 + 2 * n), mode = disp & 7, sz = ctl >> 14, c8 = ctl >> 7 & 1;
    u32 ch = (ctl >> 2 & 15) * 0x4000 + (e ? 0 : (disp >> 24 & 7) * 0x10000), sc = (ctl >> 8 & 31) * 0x800 + (e ? 0 : (disp >> 27 & 7) * 0x10000);
    const u16 *pl = (const u16 *)(pal + e * 0x400);
    u8 **pg = bg_page[e];
    int ext = disp >> 30 & 1;
    memset(out, 0, 512);
    int text = n < 2 || mode == 0 || (n == 2 && (mode == 1 || mode == 3));
    if (text) {
        u32 slot = n + (n < 2 && ctl >> 13 & 1 ? 2 : 0);
        u32 hx = IO16(r + 0x10 + 4 * n), Y = (line + IO16(r + 0x12 + 4 * n)) & (sz & 2 ? 511 : 255);
        for (u32 x = 0; x < 256; x++) {
            u32 X = (x + hx) & (sz & 1 ? 511 : 255), blk = (X >> 8) + (Y >> 8) * (sz == 3 ? 2 : 1);
            u32 t = rd2(pg, sc + blk * 0x800 + (Y >> 3 & 31) * 64 + (X >> 3 & 31) * 2);
            u32 fx = t >> 10 & 1 ? 7 - (X & 7) : X & 7, fy = t >> 11 & 1 ? 7 - (Y & 7) : Y & 7, c;
            if (c8) { c = rd(pg, ch + (t & 1023) * 64 + fy * 8 + fx); if (c) out[x] = 0x8000 | (ext ? P16(bg_ext[e][slot] + (t >> 12) * 512 + c * 2) : pl[c]); }
            else { c = rd(pg, ch + (t & 1023) * 32 + fy * 4 + fx / 2) >> 4 * (fx & 1) & 15; if (c) out[x] = 0x8000 | pl[(t >> 12) * 16 + c]; }
        }
        return;
    }
    s32 pa = (s16)IO16(r + n * 16), pc = (s16)IO16(r + n * 16 + 4), X = ref[e][n - 2][0], Y = ref[e][n - 2][1];
    int wrap = ctl >> 13 & 1, extended = mode == 5 || (n == 3 && mode >= 3);
    int bitmap = extended && c8, w = bitmap ? (int[]){128, 256, 512, 512}[sz] : 128 << sz, h = bitmap ? (int[]){128, 256, 256, 512}[sz] : w;
    if (mode == 6) return;                          /* large bitmap: not used so far */
    for (int x = 0; x < 256; x++, X += pa, Y += pc) {
        int u = X >> 8, v = Y >> 8;
        if (wrap) { u &= w - 1; v &= h - 1; } else if (u < 0 || v < 0 || u >= w || v >= h) continue;
        u32 c;
        if (bitmap) {
            u32 at = (ctl >> 8 & 31) * 0x4000;
            if (ctl & 4) out[x] = rd2(pg, at + (v * w + u) * 2);
            else if ((c = rd(pg, at + v * w + u))) out[x] = 0x8000 | pl[c];
        } else if (extended) {
            u32 t = rd2(pg, sc + ((v >> 3) * (w >> 3) + (u >> 3)) * 2), fx = t >> 10 & 1 ? 7 - (u & 7) : u & 7, fy = t >> 11 & 1 ? 7 - (v & 7) : v & 7;
            if ((c = rd(pg, ch + (t & 1023) * 64 + fy * 8 + fx))) out[x] = 0x8000 | (ext ? P16(bg_ext[e][n] + (t >> 12) * 512 + c * 2) : pl[c]);
        } else if ((c = rd(pg, ch + rd(pg, sc + (v >> 3) * (w >> 3) + (u >> 3)) * 64 + (v & 7) * 8 + (u & 7)))) out[x] = 0x8000 | pl[c];
    }
}

static int inside(int p, u32 range) {        /* window range: start in the high byte, end (exclusive) in the low byte */
    int a = range >> 8 & 255, b = range & 255;
    return a <= b ? p >= a && p < b : p >= a || p < b;
}
static u32 mix(u32 a, u32 b, u32 ea, u32 eb) {
    u32 out = 0;
    for (int s = 0; s < 15; s += 5) { u32 v = ((a >> s & 31) * ea + (b >> s & 31) * eb) >> 4; out |= (v > 31 ? 31 : v) << s; }
    return out;
}

static void engine(int e, int line, u16 *dst) {
    static Sprites o;
    u32 r = e ? 0x1000 : 0, disp = IO32(r), show = disp >> 16 & 3;
    if (e) show &= 1;
    if (show == 0 || (disp & 0x80)) { for (int x = 0; x < 256; x++) dst[x] = 0xFFFF; return; }
    u16 top[256]; u8 layer[256], semi[256] = {0};
    if (show >= 2) {                                /* plain picture from a VRAM bank */
        for (int x = 0; x < 256; x++) top[x] = show == 2 ? P16(vram + (disp >> 18 & 3) * 0x20000 + (line * 256 + x) * 2) & 0x7FFF : 0;
    } else {
        u16 bg[4][256], under[256]; u8 below[256], mask[256];
        u32 cnt = IO16(r + 0x50), alpha = IO16(r + 0x52), bright = IO16(r + 0x54) & 31, back = P16(pal + e * 0x400) & 0x7FFF;
        u32 ea = alpha & 31, eb = alpha >> 8 & 31;
        if (ea > 16) ea = 16;
        if (eb > 16) eb = 16;
        if (bright > 16) bright = 16;
        int is3d = !e && disp >> 3 & 1; u8 alpha3d[256];
        sprites(e, line, disp, &o);
        memset(mask, 0x3F, 256);
        if (disp >> 13 & 7) {
            u32 in = IO16(r + 0x48), outw = IO16(r + 0x4A);
            int w0 = disp >> 13 & 1 && inside(line, IO16(r + 0x44)), w1 = disp >> 14 & 1 && inside(line, IO16(r + 0x46)), wo = disp >> 15 & 1;
            for (int x = 0; x < 256; x++)
                mask[x] = (w0 && inside(x, IO16(r + 0x40)) ? in : w1 && inside(x, IO16(r + 0x42)) ? in >> 8 : wo && o.window[x] ? outw >> 8 : outw) & 0x3F;
        }
        for (int x = 0; x < 256; x++) { top[x] = under[x] = (u16)back; layer[x] = below[x] = 0x20; }
        for (int n = 0; n < 4; n++)
            if (disp >> (8 + n) & 1 && !(n == 0 && is3d)) background(e, n, line, disp, bg[n]);
        if (is3d) for (int x = 0; x < 256; x++) {
            int sx = x + ((s32)(IO16(0x10) << 23) >> 23);
            u32 c = sx >= 0 && sx < 256 ? gx_pixels[line][sx] : 0;
            alpha3d[x] = c >> 16; bg[0][x] = c >> 16 ? 0x8000 | (c & 0x7FFF) : 0;
        }
        for (int p = 3; p >= 0; p--) {
            for (int n = 3; n >= 0; n--) {
                if (!(disp >> (8 + n) & 1) || (IO16(r + 8 + 2 * n) & 3) != p) continue;
                for (int x = 0; x < 256; x++)
                    if (bg[n][x] >> 15 && mask[x] >> n & 1) { under[x] = top[x]; below[x] = layer[x]; top[x] = bg[n][x] & 0x7FFF; layer[x] = 1 << n; }
            }
            for (int x = 0; x < 256; x++)
                if (o.prio[x] == p && mask[x] & 16) { under[x] = top[x]; below[x] = layer[x]; top[x] = o.color[x] & 0x7FFF; layer[x] = 16; semi[x] = o.semi[x]; }
        }
        u32 fx = cnt >> 6 & 3;
        for (int x = 0; x < 256; x++) {
            int second = cnt >> 8 & below[x];
            if (layer[x] == 1 && is3d && second) { if (alpha3d[x] < 31) top[x] = mix(top[x], under[x], (alpha3d[x] + 1) / 2, (31 - alpha3d[x]) / 2); }
            else if (layer[x] == 16 && semi[x] && second) top[x] = mix(top[x], under[x], ea, eb);
            else if (mask[x] & 32 && cnt & layer[x]) {
                if (fx == 1 && second) top[x] = mix(top[x], under[x], ea, eb);
                else if (fx == 2) top[x] = mix(top[x], 0x7FFF, 16 - bright, bright);
                else if (fx == 3) top[x] = mix(top[x], 0, 16 - bright, 0);
            }
        }
    }
    u32 mb = IO16(r + 0x6C), k = mb & 31, dir = mb >> 14;
    if (k > 16) k = 16;
    for (int x = 0; x < 256; x++) {
        u32 c = top[x], v = 0;
        for (int s = 0; s < 15; s += 5) { u32 q = c >> s & 31; if (dir == 1) q += (31 - q) * k / 16; else if (dir == 2) q -= q * k / 16; v |= q << s; }
        dst[x] = (u16)v;
    }
}

void slow_ppu_line(int line) {
    if (!line) for (int e = 0; e < 2; e++) for (int n = 0; n < 2; n++) for (int y = 0; y < 2; y++) ref[e][n][y] = origin(e, n, y);
    int a_top = IO16(0x304) >> 15;
    engine(0, line, slow_screen[!a_top][line]);
    engine(1, line, slow_screen[a_top][line]);
    for (int e = 0; e < 2; e++) for (int n = 0; n < 2; n++) {
        u32 r = (e ? 0x1020 : 0x20) + n * 16;
        ref[e][n][0] += (s16)IO16(r + 2); ref[e][n][1] += (s16)IO16(r + 6);
    }
}

/* Linked with --wrap: every line is drawn by both painters and compared. */
void __real_ppu_map(const u8 *cnt, const u32 *off, const u32 *map, const u32 *len); void __real_ppu_ref_written(int e, int n, int y); void __real_ppu_line(int line);
void __wrap_ppu_map(const u8 *cnt, const u32 *off, const u32 *map, const u32 *len) { slow_ppu_map(cnt, off, map, len); __real_ppu_map(cnt, off, map, len); }
void __wrap_ppu_ref_written(int e, int n, int y) { slow_ppu_ref_written(e, n, y); __real_ppu_ref_written(e, n, y); }
void __wrap_ppu_line(int line) {
    static u32 lines, bad;
    __real_ppu_line(line);
    if (ppu_skip) return;
    slow_ppu_line(line);
    for (int s = 0; s < 2; s++) {
        lines++;
        for (int x = 0; x < 256; x++) if ((slow_screen[s][line][x] ^ screen[s][line][x]) & 0x7FFF) {
            if (bad++ < 12) printf("DIFFERENT frame %u screen %d line %d x %d: %04x, expected %04x; DISPCNT %08x/%08x BLDCNT %04x/%04x WININ %04x\n", frame, s, line, x, screen[s][line][x], slow_screen[s][line][x], IO32(0), IO32(0x1000), IO16(0x50), IO16(0x1050), IO16(0x48));
            break;
        }
    }
    if (line == 191 && frame % 300 == 0) printf("COMPARED %u lines, %u different\n", lines, bad);
}
