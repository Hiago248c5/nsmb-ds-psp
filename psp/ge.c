/* 3D painter for the PSP graphics chip; included at the end of runtime/gx.c in place of the software painter.
   The chip draws into spare video memory while the game runs on; the picture is copied out when the next frame starts.
   shortcut: only what this game was seen to use: modulated textures, transparency, perspective. No toon,
   shadow or outline, fog only as an even tint. Unusual polygons are counted in the log. */
#include <pspkernel.h>
#include <pspgu.h>

typedef struct { float u, v; u32 color; float x, y, z; } Corner;
typedef struct { u32 img, pl, stamp; const u8 *from[3]; u16 w, h, bw; u8 indexed, used; void *data; } Texture;

#define TARGET 0x110000                     /* after the two screens; depth follows */
#define POOL (3 << 20)
#define CORNERS 12000
#define TEXTURES 512
static Corner corner[CORNERS] __attribute__((aligned(64)));
static u32 commands[16384] __attribute__((aligned(64))), picture[192 * 256] __attribute__((aligned(64)));
static u8 pool[POOL] __attribute__((aligned(64)));
static u32 pool_used, corners, drawing, odd_polys;
static Texture texture[TEXTURES], *bound;

static void restart(void);
/* Newest write to any of these bytes. */
static u32 newest(const u8 *p, u32 n) {
    u32 best = 0;
    if (p < vram || p >= vram + sizeof vram) return 0;
    for (u32 i = (u32)(p - vram) >> 12, e = (u32)(p - vram + n - 1) >> 12; i <= e && i < sizeof vram_stamp / 4; i++) if (vram_stamp[i] > best) best = vram_stamp[i];
    return best;
}
static u32 full(u32 c) { return (c & 31) * 255 / 31 | (c >> 5 & 31) * 255 / 31 << 8 | (c >> 10 & 31) * 255 / 31 << 16; }
static Texture *find_texture(u32 im, u32 plt) {
    im &= 0x3FFFFFFF; plt &= 0x1FFF;
    u32 f = im >> 26 & 7, w = 8 << (im >> 20 & 7), h = 8 << (im >> 23 & 7), a = (im & 0xFFFF) * 8, h0 = (im * 2654435761u ^ plt * 40503u) >> 16 & (TEXTURES - 1), h1 = h0;
    u32 base = plt * (f == 2 ? 8 : 16), bits = (const u8[]){0, 8, 2, 4, 8, 2, 8, 16}[f], colors = (const u16[]){0, 32, 4, 16, 256, 0, 8, 0}[f];
    if (f == 5) colors = 1024;                       /* the most a block can reach is more: 4x4 palettes are assumed to be short */
    u32 size = w * h * bits / 8, idx = 0x20000 + (a & 0x1FFFF) / 2 + (a >= 0x40000 ? 0x10000 : 0);
    const u8 *from[3] = {tex[a >> 17 & 3] + (a & 0x1FFFF), colors ? texpal[base >> 14 & 7] + (base & 0x3FFF) : 0, f == 5 ? tex[idx >> 17 & 3] + (idx & 0x1FFFF) : 0};
    while (texture[h1].used && (texture[h1].img != im || texture[h1].pl != plt)) if ((h1 = (h1 + 1) & (TEXTURES - 1)) == h0) return 0;
    Texture *t = &texture[h1];
    u32 stamp = newest(from[0], size), s;
    if (from[1] && (s = newest(from[1], colors * 2)) > stamp) stamp = s;
    if (from[2] && (s = newest(from[2], size / 2)) > stamp) stamp = s;
    if (t->used && stamp <= t->stamp && !memcmp(from, t->from, sizeof from)) return t;
    /* (re)build: 8-bit pixels with a table of colours where possible, else 16-bit pixels */
    u32 flip_s = (im >> 16 & 5) == 5, flip_t = (im >> 17 & 5) == 5, W = w << flip_s, H = h << flip_t, ss = 0, ts = 0;
    while (W >> ss > 512) ss++;
    while (H >> ts > 512) ts++;
    int indexed = f == 1 || f == 4 || f == 6;
    u32 bw = W >> ss < 16 ? 16 : W >> ss, need = ((bw * (H >> ts) << !indexed) + (indexed ? 1024 : 0) + 63) & ~63u;
    if (!t->used) {
        if (pool_used + need > POOL) return 0;
        t->data = pool + pool_used; pool_used += need;
        t->used = 1; t->img = im; t->pl = plt; t->indexed = (u8)indexed; t->w = (u16)(W >> ss); t->h = (u16)(H >> ts); t->bw = (u16)bw;
    } else if (corners) restart();          /* the chip may still be reading the old one */
    t->stamp = vram_clock; memcpy(t->from, from, sizeof from);
    if (indexed) {
        u32 *clut = t->data; u8 *d = (u8 *)t->data + 1024;
        for (u32 i = 0; i < 256; i++)
            if (f == 4) clut[i] = !i && im >> 29 & 1 ? 0 : full(p16(base + i * 2)) | 0xFF000000u;
            else { u32 al = f == 1 ? (i >> 5) * 4 + (i >> 6) : i >> 3; clut[i] = full(p16(base + (i & (f == 1 ? 31 : 7)) * 2)) | al * 255 / 31 << 24; }
        for (u32 y = 0; y < t->h; y++, d += bw) {
            u32 v = y << ts; if (v >= h) v = 2 * h - 1 - v;
            const u8 *row = from[0] + v * w;
            if (!flip_s && !ss) memcpy(d, row, w);
            else for (u32 x = 0; x < t->w; x++) { u32 q = x << ss; d[x] = row[q < w ? q : 2 * w - 1 - q]; }
        }
    } else {
        u16 *d = t->data;
        for (u32 y = 0; y < t->h; y++, d += bw) for (u32 x = 0; x < t->w; x++) { u32 c = texel(im, plt, (int)(x << ss), (int)(y << ts)); d[x] = (u16)((c & 0x7FFF) | (c >> 16 ? 0x8000 : 0)); }
    }
    sceKernelDcacheWritebackRange(t->data, need);
    return t;
}

static void target(void) {
    sceGuStart(GU_DIRECT, commands);
    sceGuDrawBufferList(GU_PSM_8888, (void *)TARGET, 256);
    sceGuDepthBuffer((void *)(TARGET + 0x30000), 256);
    sceGuOffset(2048 - 128, 2048 - 96); sceGuViewport(2048, 2048, 256, 192); sceGuScissor(0, 0, 256, 192);
    sceGuDepthRange(0, 65535); sceGuDisable(GU_CLIP_PLANES); sceGuDisable(GU_CULL_FACE); sceGuDisable(GU_LIGHTING); sceGuDisable(GU_DITHER);
    sceGuEnable(GU_DEPTH_TEST); sceGuDepthFunc(GU_LESS); sceGuEnable(GU_STENCIL_TEST); sceGuEnable(GU_ALPHA_TEST); sceGuAlphaFunc(GU_GREATER, 0, 255);
    sceGuShadeModel(GU_SMOOTH); sceGuTexFunc(GU_TFX_MODULATE, GU_TCC_RGBA); sceGuTexFilter(GU_NEAREST, GU_NEAREST); sceGuTexOffset(0, 0);
    bound = 0; corners = 0;
}
static void restart(void) { sceGuFinish(); sceGuSync(0, 0); target(); }

/* Stencil doubles as the solidity of each pixel, in its top five bits. Bit 0: nothing drawn here yet.
   Bits 1-2: which polygon number blended here last, as the DS lets each number do that only once in a row.
   shortcut: three numbers at a time, the one unused for longest is forgotten; more would need another buffer. */
enum { EMPTY = 1, WHO = 6 };
static int fog_on, who[4], who_used[4], turn;
/* The two bits that stand for this polygon number. */
static u32 mark(int id) {
    int old = 1;
    for (int i = 1; i < 4; i++) { if (who[i] == id) { who_used[i] = ++turn; return (u32)i << 1; } if (who_used[i] < who_used[old]) old = i; }
    if (who[old] >= 0) {
        typedef struct { float x, y, z; } Spot; Spot *v = sceGuGetMemory(2 * sizeof *v);
        v[0] = (Spot){0, 0, 0}; v[1] = (Spot){256, 192, 0};
        sceGuDisable(GU_DEPTH_TEST); sceGuDisable(GU_ALPHA_TEST); sceGuDisable(GU_TEXTURE_2D); sceGuDepthMask(1); sceGuPixelMask((u32)~WHO << 24 | 0xFFFFFF);
        sceGuStencilFunc(GU_EQUAL, old << 1, WHO); sceGuStencilOp(GU_KEEP, GU_KEEP, GU_ZERO);
        sceGuDrawArray(GU_SPRITES, GU_VERTEX_32BITF | GU_TRANSFORM_2D, 2, 0, v);
        sceGuEnable(GU_DEPTH_TEST); sceGuEnable(GU_ALPHA_TEST);
    }
    who[old] = id; who_used[old] = ++turn;
    return (u32)old << 1;
}
static void draw(const Poly *p, const Corner *c, int n, int textured) {
    u32 f = p->img >> 26 & 7; int pa = (int)(p->attr >> 16 & 31), id = (int)(p->attr >> 24 & 63);
    #define DRAW() sceGuDrawArray(GU_TRIANGLES, GU_TEXTURE_32BITF | GU_COLOR_8888 | GU_VERTEX_32BITF | GU_TRANSFORM_3D, n, 0, c)
    if (fog_on && !p->clear && p->attr >> 15 & 1) sceGuEnable(GU_FOG); else sceGuDisable(GU_FOG);
    if (!p->clear) { sceGuDepthMask(0); sceGuStencilOp(GU_KEEP, GU_KEEP, GU_REPLACE); sceGuStencilFunc(GU_ALWAYS, 31 << 3, 255); DRAW(); return; }
    u32 me = mark(id);
    if (textured) sceGuEnable(GU_TEXTURE_2D);
    sceGuDepthMask(!(p->attr >> 11 & 1)); sceGuStencilOp(GU_KEEP, GU_KEEP, GU_REPLACE);
    /* Blend everywhere, then over nothing store colour and solidity instead, for the 2D layers to blend with. */
    sceGuEnable(GU_BLEND); sceGuPixelMask((u32)~WHO << 24); sceGuStencilFunc(GU_NOTEQUAL, (int)me, WHO); DRAW();
    sceGuDisable(GU_BLEND); sceGuPixelMask(0); sceGuDepthFunc(GU_LEQUAL);
    int steps = f == 1 || f == 6 ? 4 : 1;       /* solidity can vary inside the texture: four steps, most solid first */
    #define STEP(func) for (int i = steps - 1; i >= 0; i--) { sceGuAlphaFunc(GU_GREATER, steps > 1 ? pa * 2 * i : 0, 255); sceGuStencilFunc(func, (steps > 1 ? pa * (2 * i + 1) / 8 : pa) << 3 | (int)me, func == GU_NOTEQUAL ? 1 : 255); DRAW(); }
    STEP(GU_NOTEQUAL)
    /* Layers of smoke: the pixel is as solid as the most solid layer. */
    sceGuPixelMask(0x00FFFFFF); sceGuDepthMask(1);
    STEP(GU_GREATER)
    sceGuPixelMask(0); sceGuDepthFunc(GU_LESS); sceGuAlphaFunc(GU_GREATER, 0, 255);
}
static void use(const Texture *t) {
    if (t == bound) return;
    bound = (Texture *)t;
    if (t->indexed) { sceGuClutMode(GU_PSM_8888, 0, 255, 0); sceGuClutLoad(32, t->data); }
    sceGuTexMode(t->indexed ? GU_PSM_T8 : GU_PSM_5551, 0, 0, 0);
    sceGuTexImage(0, t->w, t->h, t->bw, (u8 *)t->data + (t->indexed ? 1024 : 0));
    sceGuTexFlush();
}
void gx_render(void) {
    u32 disp = IO16(0x60), cc = IO32(0x350), n = show->polys, ca = cc >> 16 & 31;
    int wbuf = show->swap >> 1 & 1;
    arrange();
    /* 16 bits of depth: stretch the range this frame really uses over them */
    float lo = 1e30f, hi = -1e30f;
    for (u32 i = 0; i < show->pts; i++) { float z = wbuf ? show->pt[i].w : show->pt[i].z; if (z < lo) lo = z; if (z > hi) hi = z; }
    if (wbuf && show->pts) { float far = hi; hi = 1 / lo; lo = 1 / far; }        /* by 1/w */
    if (!(hi > lo)) hi = lo + (lo > 1 ? lo * 0.01f : 0.01f);
    float k = 1.96f / (hi - lo);
    ScePspFMatrix4 id = {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}, {0, 0, 0, 1}}, pr = id;
    pr.x.x = 1 / 128.0f; pr.y.y = 1 / 96.0f;
    if (wbuf) { pr.z.z = -(0.98f + k * lo); pr.z.w = -1; pr.w.z = -k; pr.w.w = 0; }     /* w grows away from the viewer, 1/w shrinks */
    target(); turn = 0; for (int i = 1; i < 4; i++) { who[i] = -1; who_used[i] = 0; } sceGuPixelMask(0);
    sceGuSetMatrix(GU_PROJECTION, &pr); sceGuSetMatrix(GU_VIEW, &id); sceGuSetMatrix(GU_MODEL, &id);
    /* The game sets every depth to the same fog: a tint. See-through polygons over nothing never get it. A distance this long makes the chip's fog even too. */
    fog_on = disp >> 7 & 1 && !(disp >> 6 & 1);
    if (fog_on) { float clear = 1 - (io[0x37F] & 127) / 127.0f; sceGuFog((clear - 1) * 1e9f, clear * 1e9f, full(IO32(0x358))); }
    sceGuDisable(GU_BLEND); sceGuBlendFunc(GU_ADD, GU_SRC_ALPHA, GU_ONE_MINUS_SRC_ALPHA, 0, 0);
    sceGuDepthMask(0); sceGuClearColor(full(cc)); sceGuClearStencil(ca ? ca << 3 : EMPTY); sceGuClearDepth(65535);
    sceGuClear(GU_COLOR_BUFFER_BIT | GU_STENCIL_BUFFER_BIT | GU_DEPTH_BUFFER_BIT);
    for (u32 i = 0; i < n;) {
        const Poly *p = order[i];
        #define SAME(q) (!(((q)->attr ^ p->attr) & (p->clear ? 0x3F1FC830 : 0x001FC830))  && (q)->img == p->img && (q)->pl == p->pl && (q)->clear == p->clear)
        if (p->attr >> 4 & 3 || p->attr >> 14 & 1) odd_polys++;
        int textured = disp & 1 && p->img >> 26 & 7;
        const Texture *t = 0;
        if (textured && !(t = find_texture(p->img, p->pl))) {
            restart(); memset(texture, 0, sizeof texture); pool_used = 0;
            if (!(t = find_texture(p->img, p->pl))) { i++; continue; }
        }
        u32 want = 0, end = i;
        while (end < n && SAME(order[end]) && want + 3 * (order[end]->n - 2) <= 1500) want += 3 * (order[end++]->n - 2);
        if (corners + want > CORNERS) restart();
        if (t) { sceGuEnable(GU_TEXTURE_2D); use(t); sceGuTexScale(1.0f / (8 << (p->img >> 20 & 7) << ((p->img >> 16 & 5) == 5)), 1.0f / (8 << (p->img >> 23 & 7) << ((p->img >> 17 & 5) == 5)));
                 sceGuTexWrap(p->img >> 16 & 1 ? GU_REPEAT : GU_CLAMP, p->img >> 17 & 1 ? GU_REPEAT : GU_CLAMP); }
        else sceGuDisable(GU_TEXTURE_2D);
        Corner *first = corner + corners, *c = first;
        u32 alpha = (p->attr >> 16 & 31) * 255 / 31 << 24;
        for (; i < end; i++) {
            p = order[i];
            if (!alpha) continue;
            const Pt *q = show->pt + p->first; Corner v[12];
            for (u32 j = 0; j < p->n; j++) {
                float w = q[j].w, m = wbuf ? w : 1; int rgb[3];
                for (int x = 0; x < 3; x++) { rgb[x] = (int)(q[j].a[2 + x] * (255 / 31.0f) + 0.5f); if (rgb[x] > 255) rgb[x] = 255; }
                v[j] = (Corner){q[j].a[0], q[j].a[1], (u32)rgb[0] | (u32)rgb[1] << 8 | (u32)rgb[2] << 16 | alpha, (q[j].x - 128) * m, (96 - q[j].y) * m, wbuf ? -w : (q[j].z - lo) * k - 0.98f};
            }
            for (u32 j = 2; j < p->n; j++) { *c++ = v[0]; *c++ = v[j - 1]; *c++ = v[j]; }
        }
        int count = (int)(c - first);
        if (!count) continue;
        sceKernelDcacheWritebackRange(first, (u32)count * sizeof *c);
        corners += (u32)count;
        draw(p, first, count, textured);
    }
    sceGuDepthMask(0);
    sceGuCopyImage(GU_PSM_8888, 0, 0, 256, 192, 256, (void *)(0x04000000 + TARGET), 0, 0, 256, picture);
    sceGuTexSync();
    sceGuFinish();
    drawing = 1;
    if (odd_polys && frame % 600 < 2) { printf("[%u] %u polygon groups use 3D features that are not drawn\n", frame, odd_polys); odd_polys = 0; }
}
void gx_finish(void) {
    if (!drawing) return;
    drawing = 0;
    sceGuSync(0, 0);
    sceKernelDcacheInvalidateRange(picture, sizeof picture);
    for (int y = 0; y < 192; y++) {
        const u32 *s = picture + y * 256, *e = s + 256; u32 all = ~0u;
        for (; s < e && all >> 27 == 31; s += 8) all &= s[0] & s[1] & s[2] & s[3] & s[4] & s[5] & s[6] & s[7];
        s = e - 256;
        if (all >> 27 == 31) {                  /* solid: eight pixels at a time to 16 bits */
            for (u16 *o = gx_flat[y]; s < e; s += 8, o += 8)
                __asm__ volatile ("lv.q C000, 0(%0)\n lv.q C010, 16(%0)\n vt5551.q C020, C000\n vt5551.q C022, C010\n sv.q C020, 0(%1)" : : "r"(s), "r"(o) : "memory");
            gx_row[y] = (Row){0, 256, 0, 1};
            continue;
        }
        u32 *d = gx_pixels[y], seen = 31; int a = 0, b = 256;
        while (a < 256 && !(s[a] >> 27)) a++;
        while (b > a && !(s[b - 1] >> 27)) b--;
        for (int x = a; x < b; x++) { u32 c = s[x], al = c >> 27; d[x] = al ? (c >> 3 & 31) | (c >> 6 & 0x3E0) | (c >> 9 & 0x7C00) | al << 16 : 0; if (al) seen &= al; }
        gx_row[y] = (Row){(s16)a, (s16)b, seen != 31, 0};
    }
}
void gx_expand(int line) { if (gx_row[line].solid) for (int x = 0; x < 256; x++) gx_pixels[line][x] = (gx_flat[line][x] & 0x7FFF) | 31 << 16; }
