/* 2D graphics, one scanline at a time, eight pixels at a time where possible.
   tests/ppu_reference.c is the simple version this one is checked against. Engine A's 3D layer comes from gx.c.
   shortcut: no mosaic; add it if a scene looks wrong without it. */
#include <string.h>
#include "nds.h"

u16 screen[2][192][256] __attribute__((aligned(64)));      /* 0 top, 1 bottom; 15-bit colour, red lowest */
int late, ppu_skip;                               /* set to leave out drawing for a frame */
static u8 blank[0x4000] __attribute__((aligned(4)));
static u8 *bg_page[2][32], *obj_page[2][32];        /* 16 KB pages */
static u8 *bg_ext[2][4], *obj_ext[2];               /* extended palettes: 8 KB slots */
static s32 ref[2][2][2];                            /* running affine origin: engine, BG2/3, x/y */

static int remapped = 1;
/* Called whenever a VRAM bank is remapped. */
void ppu_map(const u8 *cnt, const u32 *off, const u32 *map, const u32 *len) {
    for (int i = 0; i < 32; i++) bg_page[0][i] = bg_page[1][i] = obj_page[0][i] = obj_page[1][i] = blank;
    remapped = 1;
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
void ppu_ref_written(int e, int n, int y) { ref[e][n][y] = origin(e, n, y); }

static inline u8 rd(u8 **page, u32 a) { return page[a >> 14 & 31][a & 0x3FFF]; }
static inline u16 rd2(u8 **page, u32 a) { return P16(page[a >> 14 & 31] + (a & 0x3FFE)); }

/* ---- the line being built; margins let tiles hang over both ends ---- */
#define EDGE 8
#define LINE (256 + 2 * EDGE)
static u16 top_[LINE] __attribute__((aligned(4))), under_[LINE]; static u8 tag_[LINE], below_[LINE], mask_[LINE];
#define top (top_ + EDGE)
#define under (under_ + EDGE)
#define tag (tag_ + EDGE)
#define below (below_ + EDGE)
#define mask (mask_ + EDGE)
enum { PLAIN, TAGGED, SAVED, MASKED };      /* what to keep: colour; + layer; + what was under it; + only where the window allows */
#define FAST static inline __attribute__((always_inline))
FAST void put(int keep, int x, u32 c, u32 id) {
    if (keep == MASKED && !(mask[x] & id)) return;
    if (keep >= SAVED) { under[x] = top[x]; below[x] = tag[x]; }
    top[x] = (u16)c;
    if (keep) tag[x] = (u8)id;
}

/* ---- sprites ---- */
#define SIDE 128
static u16 color_[256 + 2 * SIDE]; static u8 prio_[256 + 2 * SIDE], semi_[256 + 2 * SIDE], window_[256 + 2 * SIDE];
#define scolor (color_ + SIDE)
#define sprio (prio_ + SIDE)
#define ssemi (semi_ + SIDE)
#define swindow (window_ + SIDE)
static struct { s16 y, x; u8 w, h, bw, bh; u16 a0, a1, a2; } active[2][128];
static int actives[2];
static u32 used, any_semi;                          /* priorities present on this line; see-through sprites present */

static void list_sprites(int e) {
    static const u8 W[3][4] = {{8, 16, 32, 64}, {16, 32, 32, 64}, {8, 8, 16, 32}}, H[3][4] = {{8, 16, 32, 64}, {8, 8, 16, 32}, {16, 32, 32, 64}};
    const u8 *oa = oam + e * 0x400;
    int n = 0;
    for (int i = 0; i < 128; i++) {
        u32 a0 = P16(oa + i * 8), a1 = P16(oa + i * 8 + 2);
        int affine = a0 >> 8 & 1, shape = a0 >> 14, x = (int)(a1 & 511);
        if ((!affine && a0 >> 9 & 1) || shape == 3) continue;
        int w = W[shape][a1 >> 14], h = H[shape][a1 >> 14], twice = affine && a0 >> 9 & 1;
        if (x >= 256) x -= 512;
        if (x + (w << twice) <= 0) continue;
        active[e][n].y = (s16)(a0 & 255); active[e][n].x = (s16)x; active[e][n].w = (u8)w; active[e][n].h = (u8)h;
        active[e][n].bw = (u8)(w << twice); active[e][n].bh = (u8)(h << twice);
        active[e][n].a0 = (u16)a0; active[e][n].a1 = (u16)a1; active[e][n].a2 = P16(oa + i * 8 + 4); n++;
    }
    actives[e] = n;
}
static void sprites(int e, int line, u32 disp) {
    const u16 *pl = (const u16 *)(pal + e * 0x400 + 0x200);
    u8 **pg = obj_page[e]; int one_d = disp >> 4 & 1, clean = 0;
    used = any_semi = 0;
    if (!(disp >> 12 & 1)) { if (disp >> 15 & 1) memset(swindow, 0, 256); return; }
    if (disp >> 15 & 1) memset(swindow, 0, 256);
    for (int i = 0; i < actives[e]; i++) {
        int y = (line - active[e][i].y) & 255, w = active[e][i].w, h = active[e][i].h, bw = active[e][i].bw, bh = active[e][i].bh, x0 = active[e][i].x;
        if (y >= bh) continue;
        if (!clean) { memset(sprio, 4, 256); clean = 1; }
        u32 a0 = active[e][i].a0, a1 = active[e][i].a1, a2 = active[e][i].a2;
        int mode = a0 >> 10 & 3, pr = a2 >> 10 & 3, c8 = a0 >> 13 & 1, semi = mode == 3 ? 2 : mode == 1;
        u32 base = (a2 & 1023) * (one_d ? 32u << (disp >> 20 & 3) : 32);
        const u16 *p = c8 ? disp >> 31 ? (const u16 *)(obj_ext[e] + (a2 >> 12) * 512) : pl : pl + (a2 >> 12) * 16;
        if (mode != 2) { used |= 1u << pr; if (semi) any_semi = 1; }
        if (!(a0 >> 8 & 1) && mode < 2) {               /* the common case: whole tile rows */
            int v = a1 >> 13 & 1 ? h - 1 - y : y, flip = a1 >> 12 & 1;
            u32 row = base + (one_d ? (u32)(v >> 3) * (w >> 3) * (c8 ? 64 : 32) : (u32)(v >> 3) * 1024) + (v & 7) * (c8 ? 8 : 4);
            for (int t = 0; t < w; t += 8, row += c8 ? 64 : 32) {
                int x = x0 + (flip ? w - 8 - t : t);
                if (x <= -8 || x >= 256) continue;
                const u32 *q = (const u32 *)(pg[row >> 14 & 31] + (row & 0x3FFC));
                #define PIXEL(k, c) { u32 n_ = (c); if (n_) { int sx = x + (flip ? 7 - (k) : (k)); if (pr < sprio[sx]) { sprio[sx] = (u8)pr; scolor[sx] = p[n_] & 0x7FFF; ssemi[sx] = (u8)semi; } } }
                if (c8) { u32 a = q[0], b = q[1]; if (a) for (int k = 0; k < 4; k++, a >>= 8) PIXEL(k, a & 255) if (b) for (int k = 4; k < 8; k++, b >>= 8) PIXEL(k, b & 255) }
                else { u32 a = q[0]; for (int k = 0; a; k++, a >>= 4) PIXEL(k, a & 15) }
            }
            continue;
        }
        s32 pa = 256, pb = 0, pc = 0, pd = 256;
        if (a0 >> 8 & 1) {
            const u8 *m = oam + e * 0x400 + (a1 >> 9 & 31) * 32;
            pa = (s16)P16(m + 6); pb = (s16)P16(m + 14); pc = (s16)P16(m + 22); pd = (s16)P16(m + 30);
        }
        for (int x = x0 < 0 ? -x0 : 0; x < bw && x0 + x < 256; x++) {
            int sx = x0 + x, u, v;
            if (a0 >> 8 & 1) {
                int dx = x - bw / 2, dy = y - bh / 2;
                u = ((pa * dx + pb * dy) >> 8) + w / 2; v = ((pc * dx + pd * dy) >> 8) + h / 2;
                if (u < 0 || v < 0 || u >= w || v >= h) continue;
            } else { u = a1 >> 12 & 1 ? w - 1 - x : x; v = a1 >> 13 & 1 ? h - 1 - y : y; }
            u32 c, col;
            if (mode == 3) {                        /* bitmap sprite */
                u32 a = disp >> 6 & 1 ? (a2 & 1023) * (128u << (disp >> 22 & 1)) + (v * w + u) * 2
                      : disp >> 5 & 1 ? ((a2 & 31) * 16 + (a2 & 0x3E0) * 128) + v * 512 + u * 2 : ((a2 & 15) * 16 + (a2 & 0x3F0) * 128) + v * 256 + u * 2;
                col = rd2(pg, a);
                if (!(col >> 15)) continue;
            } else {
                int tile = one_d ? (v >> 3) * (w >> 3) + (u >> 3) : 0;
                if (c8) c = rd(pg, base + (one_d ? tile * 64 : (v >> 3) * 1024 + (u >> 3) * 64) + (v & 7) * 8 + (u & 7));
                else c = rd(pg, base + (one_d ? tile * 32 : (v >> 3) * 1024 + (u >> 3) * 32) + (v & 7) * 4 + (u & 7) / 2) >> 4 * (u & 1) & 15;
                if (!c) continue;
                if (mode == 2) { swindow[sx] = 1; continue; }
                col = p[c];
            }
            if (pr < sprio[sx]) { sprio[sx] = (u8)pr; scolor[sx] = col & 0x7FFF; ssemi[sx] = (u8)semi; }
        }
    }
}
FAST void sprite_layer(int keep, int pr) {
    for (int x = 0; x < 256; x++) if (sprio[x] == pr) put(keep, x, scolor[x], 16);
}

/* ---- backgrounds ---- */
typedef struct { const u8 *rows[4]; const u16 *pl; u8 **pg; u32 ch, width; int u, fy, c8, ext, wrap; } Tiles;     /* rows: 32 map entries each */
FAST void tile_line(int keep, const Tiles *t, u32 id) {
    int x = -(t->u & 7), col = t->u >> 3;
    for (; x < 256; x += 8, col++) {
        u32 c = (u32)col;
        if (t->wrap) c &= t->width - 1; else if (c >= t->width) continue;
        u32 m = ((const u16 *)t->rows[c >> 5])[c & 31], fy = m >> 11 & 1 ? 7 - t->fy : t->fy, flip = m >> 10 & 1;
        #define SPOT(k, c) { u32 n_ = (c); if (n_) put(keep, x + (flip ? 7 - (k) : (k)), p[n_] & 0x7FFF, id); }
        if (t->c8) {
            u32 a = t->ch + (m & 1023) * 64 + fy * 8; const u32 *q = (const u32 *)(t->pg[a >> 14 & 31] + (a & 0x3FF8));
            u32 l = q[0], r = q[1];
            if (!(l | r)) continue;
            const u16 *p = t->ext ? t->pl + (m >> 12) * 256 : t->pl;
            if (flip) { u32 z = __builtin_bswap32(l); l = __builtin_bswap32(r); r = z; }
            #define DOT(k, c) { u32 n_ = (c); if (n_) put(keep, x + (k), p[n_] & 0x7FFF, id); }
            DOT(0, l & 255) DOT(1, l >> 8 & 255) DOT(2, l >> 16 & 255) DOT(3, l >> 24) DOT(4, r & 255) DOT(5, r >> 8 & 255) DOT(6, r >> 16 & 255) DOT(7, r >> 24)
        } else {
            u32 a = t->ch + (m & 1023) * 32 + fy * 4, l = *(const u32 *)(t->pg[a >> 14 & 31] + (a & 0x3FFC));
            const u16 *p = t->pl + (m >> 12) * 16;
            if (flip) for (int k = 7; l; k--, l >>= 4) DOT(k, l & 15) else for (int k = 0; l; k++, l >>= 4) DOT(k, l & 15)
        }
    }
}
static void draw_tiles(int keep, const Tiles *t, u32 id) {
    if (keep == PLAIN) tile_line(PLAIN, t, id); else if (keep == TAGGED) tile_line(TAGGED, t, id); else if (keep == SAVED) tile_line(SAVED, t, id); else tile_line(MASKED, t, id);
}
static void background(int e, int n, int line, u32 disp, int keep) {
    u32 r = e ? 0x1000 : 0, ctl = IO16(r + 8 + 2 * n), mode = disp & 7, sz = ctl >> 14, c8 = ctl >> 7 & 1, id = 1u << n;
    u32 ch = (ctl >> 2 & 15) * 0x4000 + (e ? 0 : (disp >> 24 & 7) * 0x10000), sc = (ctl >> 8 & 31) * 0x800 + (e ? 0 : (disp >> 27 & 7) * 0x10000);
    const u16 *pl = (const u16 *)(pal + e * 0x400);
    u8 **pg = bg_page[e];
    int ext = disp >> 30 & 1;
    #define ROW(a) (pg[(a) >> 14 & 31] + ((a) & 0x3FFE))
    if (n < 2 || mode == 0 || (n == 2 && (mode == 1 || mode == 3))) {
        u32 Y = (line + IO16(r + 0x12 + 4 * n)) & (sz & 2 ? 511 : 255), at = sc + (Y >> 8) * (sz == 3 ? 0x1000 : 0x800) + (Y >> 3 & 31) * 64;
        Tiles t = {{ROW(at), ROW(at + 0x800)}, c8 && ext ? (const u16 *)bg_ext[e][n + (n < 2 && ctl >> 13 & 1 ? 2 : 0)] : pl, pg, ch, sz & 1 ? 64 : 32, IO16(r + 0x10 + 4 * n) & 511, (int)(Y & 7), (int)c8, ext, 1};
        draw_tiles(keep, &t, id);
        return;
    }
    if (mode == 6) return;                          /* large bitmap: not used so far */
    s32 pa = (s16)IO16(r + n * 16), pc = (s16)IO16(r + n * 16 + 4), X = ref[e][n - 2][0], Y = ref[e][n - 2][1];
    int wrap = ctl >> 13 & 1, extended = mode == 5 || (n == 3 && mode >= 3);
    int bitmap = extended && c8, w = bitmap ? (int[]){128, 256, 512, 512}[sz] : 128 << sz, h = bitmap ? (int[]){128, 256, 256, 512}[sz] : w;
    if (extended && !bitmap && pa == 256 && pc == 0) {
        int v = Y >> 8;
        if (wrap) v &= h - 1; else if (v < 0 || v >= h) return;
        u32 at = sc + (v >> 3) * (w >> 3) * 2;
        Tiles t = {{ROW(at), ROW(at + 64), ROW(at + 128), ROW(at + 192)}, ext ? (const u16 *)bg_ext[e][n] : pl, pg, ch, (u32)w >> 3, X >> 8, v & 7, 1, ext, wrap};
        draw_tiles(keep, &t, id);
        return;
    }
    for (int x = 0; x < 256; x++, X += pa, Y += pc) {
        int u = X >> 8, v = Y >> 8;
        if (wrap) { u &= w - 1; v &= h - 1; } else if (u < 0 || v < 0 || u >= w || v >= h) continue;
        u32 c;
        if (bitmap) {
            u32 at = (ctl >> 8 & 31) * 0x4000;
            if (ctl & 4) { c = rd2(pg, at + (v * w + u) * 2); if (!(c >> 15)) continue; }
            else { c = rd(pg, at + v * w + u); if (!c) continue; c = pl[c]; }
        } else if (extended) {
            u32 t = rd2(pg, sc + ((v >> 3) * (w >> 3) + (u >> 3)) * 2), fx = t >> 10 & 1 ? 7 - (u & 7) : u & 7, fy = t >> 11 & 1 ? 7 - (v & 7) : v & 7;
            c = rd(pg, ch + (t & 1023) * 64 + fy * 8 + fx); if (!c) continue;
            c = ext ? P16(bg_ext[e][n] + (t >> 12) * 512 + c * 2) : pl[c];
        } else { c = rd(pg, ch + rd(pg, sc + (v >> 3) * (w >> 3) + (u >> 3)) * 64 + (v & 7) * 8 + (u & 7)); if (!c) continue; c = pl[c]; }
        put(keep, x, c & 0x7FFF, id);
    }
}
static const u32 *line3d; static const u16 *line3d_flat; static int shift3d; static Row row3d;
static void layer3d(int keep) {
    if (row3d.solid && keep <= TAGGED && !shift3d) { memcpy(top, line3d_flat, 512); if (keep) memset(tag, 1, 256); return; }
    int a = row3d.from - shift3d, b = row3d.to - shift3d;
    if (a < 0) a = 0;
    if (b > 256) b = 256;
    for (int x = a; x < b; x++) { u32 c = line3d[x + shift3d]; if (c >> 16) put(keep, x, c & 0x7FFF, 1); }
}

static int inside(int p, u32 range) {        /* window range: start in the high byte, end (exclusive) in the low byte */
    int a = range >> 8 & 255, b = range & 255;
    return a <= b ? p >= a && p < b : p >= a || p < b;
}
static void span(u32 range, u32 allow) {
    int a = range >> 8 & 255, b = range & 255;
    if (a <= b) memset(mask + a, (int)allow, (size_t)(b - a)); else { memset(mask, (int)allow, (size_t)b); memset(mask + a, (int)allow, (size_t)(256 - a)); }
}
static u32 mix(u32 a, u32 b, u32 ea, u32 eb) {
    u32 out = 0;
    for (int s = 0; s < 15; s += 5) { u32 v = ((a >> s & 31) * ea + (b >> s & 31) * eb) >> 4; out |= (v > 31 ? 31 : v) << s; }
    return out;
}
/* Towards white (dir 1) or black (dir 2) by k sixteenths. */
static void fade(u16 *p, int dir, u32 k) {
    u32 t[3][32];
    for (u32 c = 0; c < 32; c++) { u32 v = dir == 1 ? c + ((31 - c) * k >> 4) : c - (c * k >> 4); t[0][c] = v; t[1][c] = v << 5; t[2][c] = v << 10; }
    for (int x = 0; x < 256; x++) { u32 c = p[x]; p[x] = (u16)(t[0][c & 31] | t[1][c >> 5 & 31] | t[2][c >> 10 & 31]); }
}

static void engine(int e, int line, u16 *dst) {
    u32 r = e ? 0x1000 : 0, disp = IO32(r), show = disp >> 16 & 3;
    if (e) show &= 1;
    if (show == 0 || (disp & 0x80)) { memset(dst, 0xFF, 512); return; }
    if (show >= 2) {                                /* plain picture from a VRAM bank */
        if (show == 2) memcpy(dst, vram + (disp >> 18 & 3) * 0x20000 + line * 512, 512); else memset(dst, 0, 512);
    } else {
        u32 cnt = IO16(r + 0x50), alpha = IO16(r + 0x52), bright = IO16(r + 0x54) & 31, back = P16(pal + e * 0x400) & 0x7FFF;
        u32 ea = alpha & 31, eb = alpha >> 8 & 31, on = disp >> 8 & 31, fx = cnt >> 6 & 3, effects = 1;
        int is3d = !e && disp >> 3 & 1, masked = 0;
        if (ea > 16) ea = 16;
        if (eb > 16) eb = 16;
        if (bright > 16) bright = 16;
        if (!line) list_sprites(e);
        sprites(e, line, disp);
        if (disp >> 13 & 7) {
            u32 in = IO16(r + 0x48), outw = IO16(r + 0x4A), h0 = IO16(r + 0x40), h1 = IO16(r + 0x42);
            int w0 = disp >> 13 & 1 && inside(line, IO16(r + 0x44)), w1 = disp >> 14 & 1 && inside(line, IO16(r + 0x46)), wo = disp >> 15 & 1;
            if (!w0 && !w1 && !wo) { on &= outw; effects = outw >> 5 & 1; }     /* the same rule for the whole line */
            else {
                masked = 1;
                memset(mask_, (int)(outw & 0x3F), LINE);
                if (wo) for (int x = 0; x < 256; x++) if (swindow[x]) mask[x] = outw >> 8 & 0x3F;
                if (w1) span(h1, in >> 8 & 0x3F);
                if (w0) span(h0, in & 0x3F);
            }
        }
        if (!effects) fx = 0;
        u32 second = cnt >> 8 & 0x3F, save = fx == 1 && second ? cnt & 0x3F : 0;
        if (is3d) { row3d = gx_row[line]; if (!row3d.soft) save &= ~1u; else if (second) save |= 1; }      /* solid 3D does not mix */
        if (any_semi && second) save |= 16;
        int plain = !masked && !save && (fx < 2 || !(cnt & 0x3F) || !bright);
        for (int x = 0; x < 128; x++) ((u32 *)top)[x] = back << 16 | back;
        if (!plain) memset(tag_, 0x20, LINE);
        if (is3d) { line3d = gx_pixels[line]; line3d_flat = gx_flat[line]; shift3d = (s32)(IO16(0x10) << 23) >> 23; if (masked || shift3d) gx_expand(line); }
        for (int p = 3; p >= 0; p--) {
            for (int n = 3; n >= 0; n--) {
                if (!(on >> n & 1) || (IO16(r + 8 + 2 * n) & 3) != p) continue;
                int keep = plain ? PLAIN : masked ? MASKED : save >> n & 1 ? SAVED : TAGGED;
                if (n == 0 && is3d) layer3d(keep); else background(e, n, line, disp, keep);
            }
            if (on >> 4 & 1 && used >> p & 1) { if (plain) sprite_layer(PLAIN, p); else if (masked) sprite_layer(MASKED, p); else if (save & 16) sprite_layer(SAVED, p); else sprite_layer(TAGGED, p); }
        }
        if (!plain) {
            u32 paler[32], darker[32];
            if (fx >= 2) for (u32 c = 0; c < 32; c++) { paler[c] = (c * (16 - bright) + 31 * bright) >> 4; darker[c] = c * (16 - bright) >> 4; }
            const u32 *shade = fx == 2 ? paler : darker;
            for (int x = 0; x < 256; x++) {
                u32 id = tag[x];
                int over = save & id && second & below[x];
                if (id == 1 && is3d && over) { u32 a = line3d[x + shift3d] >> 16; if (a < 31) top[x] = (u16)mix(top[x], under[x], (a + 1) / 2, (31 - a) / 2); }
                else if (id == 16 && ssemi[x] && over) top[x] = (u16)mix(top[x], under[x], ea, eb);
                else if (fx && cnt & id && (!masked || mask[x] & 32)) {
                    if (fx == 1) { if (over) top[x] = (u16)mix(top[x], under[x], ea, eb); }
                    else { u32 c = top[x]; top[x] = (u16)(shade[c & 31] | shade[c >> 5 & 31] << 5 | shade[c >> 10 & 31] << 10); }
                }
            }
        }
        memcpy(dst, top, 512);
    }
    u32 mb = IO16(r + 0x6C), k = mb & 31, dir = mb >> 14;
    if (k && (dir == 1 || dir == 2)) fade(dst, (int)dir, k > 16 ? 16 : k);
}

/* The second engine often shows the same picture for many frames: a line is drawn again only if something it uses changed. */
static u8 moved[192];                       /* lines of the second engine whose sprites changed since the last picture */
static void sprites_moved(void) {
    static const u8 H[4][4] = {{8, 16, 32, 64}, {8, 8, 16, 32}, {16, 32, 32, 64}, {64, 64, 64, 64}};
    static u8 old[0x400]; static u32 seen;
    memset(moved, 0, sizeof moved);
    if (seen > oam_stamp[1]) return;
    const u8 *now = oam + 0x400; seen = vram_clock;
    for (int i = 0; i < 128; i++) {
        const u8 *o[2] = {old + i * 8, now + i * 8};
        if (P16(o[0] + 6) != P16(o[1] + 6)) memset(moved, 1, sizeof moved);         /* turned or scaled */
        if (P32(o[0]) == P32(o[1]) && P16(o[0] + 4) == P16(o[1] + 4)) continue;
        for (int k = 0; k < 2; k++) {
            u32 a = P16(o[k]);
            if ((a >> 8 & 3) == 2) continue;    /* switched off */
            for (int h = H[a >> 14][P16(o[k] + 2) >> 14] << ((a >> 8 & 3) == 3), y = (int)(a & 255); h--; y++) if ((y & 255) < 192) moved[y & 255] = 1;
        }
    }
    memcpy(old, now, sizeof old); list_sprites(1);
}
static int same_as_before(int line, const u16 *dst) {
    static struct { u32 regs[28], when; s32 ref[4]; const u16 *dst; } old[192];
    static u8 *pages[72]; static u32 mapped, newest, looked, began;
    if (!line) { sprites_moved(); began = vram_clock; }
    if (remapped) {
        u8 *now[72];
        memcpy(now, bg_page[1], sizeof bg_page[1]); memcpy(now + 32, obj_page[1], sizeof obj_page[1]); memcpy(now + 64, bg_ext[1], sizeof bg_ext[1]); now[68] = obj_ext[1]; now[69] = now[70] = now[71] = 0;
        if (memcmp(now, pages, sizeof now)) { memcpy(pages, now, sizeof now); mapped = vram_clock; }
        remapped = 0; looked = 0;
    }
    if (looked <= touched) {
    newest = mapped; looked = vram_clock;
    if (pal_stamp[1] > newest) newest = pal_stamp[1];
    for (int i = 0; i < 70; i++) {
        if (!pages[i] || pages[i] == blank || (i && pages[i] == pages[i - 1])) continue;
        const u32 *s = vram_stamp + ((u32)(pages[i] - vram) >> 12);
        for (int k = 0; k < (i < 64 ? 4 : 2); k++) if (s[k] > newest) newest = s[k];
    }
    }
    if (!moved[line] && oam_stamp[1] < began && old[line].when > newest && old[line].dst == dst && !memcmp(old[line].regs, io + 0x1000, 0x70) && !memcmp(old[line].ref, ref[1], sizeof ref[1])) return 1;
    old[line].when = vram_clock; old[line].dst = dst; memcpy(old[line].regs, io + 0x1000, 0x70); memcpy(old[line].ref, ref[1], sizeof ref[1]);
    return 0;
}

/* Display capture: engine A's picture goes to a bank of video memory too. Some minigames show 3D on both screens
   this way, by drawing one screen each frame and showing the captured one on the other.
   shortcut: only the finished picture or the 3D layer as the source, no mixing with memory; the log tells if a scene wants that. */
static void capture(int line, const u16 *from) {
    static u32 on; u32 ctl = IO32(0x64), bank = ctl >> 16 & 3, size = ctl >> 20 & 3;
    if (!line) on = ctl >> 31;
    if (!on) return;
    if (line == 191) IO32(0x64) &= 0x7FFFFFFF;
    if (ppu_skip || (io[0x240 + bank] & 0x87) != 0x80) return;      /* the bank must be free for it */
    static int told; if (ctl >> 29 & 3 && !told++) printf("[%u] capture %08x wants mixing\n", frame, ctl);
    int w = size ? 256 : 128, h = (const u8[]){128, 64, 128, 192}[size];
    if (line >= h) return;
    u32 at = bank * 0x20000 + (((ctl >> 18 & 3) * 0x8000 + (u32)(line * w * 2)) & 0x1FFFF);
    u16 *to = (u16 *)(vram + at); const u32 *layer = gx_pixels[line];
    if (ctl >> 24 & 1) gx_expand(line);
    if (ctl >> 24 & 1) for (int x = 0; x < w; x++) to[x] = (u16)((layer[x] & 0x7FFF) | (layer[x] >> 16 ? 0x8000 : 0));
    else for (int x = 0; x < w; x++) to[x] = from[x] | 0x8000;
    vram_stamp[at >> 12] = touched = vram_clock;
}

void ppu_line(int line) {
    if (!line) for (int e = 0; e < 2; e++) for (int n = 0; n < 2; n++) for (int y = 0; y < 2; y++) ref[e][n][y] = origin(e, n, y);
    int a_top = IO16(0x304) >> 15;
    if (!ppu_skip) {
        engine(0, line, screen[!a_top][line]);
        if (!same_as_before(line, screen[a_top][line])) engine(1, line, screen[a_top][line]);
    }
    capture(line, screen[!a_top][line]);
    for (int e = 0; e < 2; e++) for (int n = 0; n < 2; n++) {
        u32 r = (e ? 0x1020 : 0x20) + n * 16;
        ref[e][n][0] += (s16)IO16(r + 2); ref[e][n][1] += (s16)IO16(r + 6);
    }
}
