/* 3D graphics: the DS geometry engine and a software polygon painter.
   shortcut: no wireframe, clear image or anti-aliasing; add them if a scene looks wrong without them. */
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "nds.h"

Row gx_row[192]; u16 gx_flat[192][256] __attribute__((aligned(64)));
u32 gx_pixels[192][256];                    /* 15-bit colour, alpha (0-31) in bits 16-20 */

/* ---- texture memory ---- */
static u8 none[0x20000], *tex[4] = {none, none, none, none}, *texpal[8] = {none, none, none, none, none, none, none, none};
void gx_map(const u8 *cnt, const u32 *off) {
    for (int i = 0; i < 4; i++) tex[i] = none;
    for (int i = 0; i < 8; i++) texpal[i] = none;
    for (int i = 0; i < 7; i++) {
        if ((cnt[i] & 0x87) != 0x83) continue;
        int o = cnt[i] >> 3 & 3;
        if (i < 4) tex[o] = vram + off[i];
        else if (i == 4) for (int k = 0; k < 4; k++) texpal[k] = vram + off[i] + 0x4000 * k;
        else texpal[(o & 1) + (o >> 1) * 4] = vram + off[i];
    }
}
static inline u32 t8(u32 a) { return tex[a >> 17 & 3][a & 0x1FFFF]; }
static inline u32 t16(u32 a) { return P16(tex[a >> 17 & 3] + (a & 0x1FFFE)); }
static inline u32 p16(u32 a) { return P16(texpal[a >> 14 & 7] + (a & 0x3FFE)); }

/* Colour in bits 0-14, alpha in bits 16-20. */
static u32 average(u32 a, u32 b, u32 wa, u32 wb, int sh) {
    u32 o = 0;
    for (int s = 0; s < 15; s += 5) o |= ((a >> s & 31) * wa + (b >> s & 31) * wb) >> sh << s;
    return o;
}
static u32 texel(u32 img, u32 pl, int s, int t) {
    int w = 8 << (img >> 20 & 7), h = 8 << (img >> 23 & 7);
    if (img >> 16 & 1) { int f = img >> 18 & 1 && s & w; s &= w - 1; if (f) s = w - 1 - s; } else s = s < 0 ? 0 : s >= w ? w - 1 : s;
    if (img >> 17 & 1) { int f = img >> 19 & 1 && t & h; t &= h - 1; if (f) t = h - 1 - t; } else t = t < 0 ? 0 : t >= h ? h - 1 : t;
    u32 a = (img & 0xFFFF) * 8, n = t * w + s, c, clear = img >> 29 & 1, base = (pl & 0x1FFF) * 16;
    switch (img >> 26 & 7) {
    case 1: c = t8(a + n); return (p16(base + (c & 31) * 2) & 0x7FFF) | ((c >> 5) * 4 + (c >> 6)) << 16;
    case 2: c = t8(a + n / 4) >> (n & 3) * 2 & 3; return !c && clear ? 0 : (p16(base / 2 + c * 2) & 0x7FFF) | 31 << 16;
    case 3: c = t8(a + n / 2) >> (n & 1) * 4 & 15; return !c && clear ? 0 : (p16(base + c * 2) & 0x7FFF) | 31 << 16;
    case 4: c = t8(a + n); return !c && clear ? 0 : (p16(base + c * 2) & 0x7FFF) | 31 << 16;
    case 5: {
        u32 b = a + (t / 4 * (w / 4) + s / 4) * 4, i = t16(0x20000 + (b & 0x1FFFF) / 2 + (b >= 0x40000 ? 0x10000 : 0)), q = base + (i & 0x3FFF) * 4;
        c = t8(b + (t & 3)) >> (s & 3) * 2 & 3;
        u32 v;
        if (c < 2) v = p16(q + c * 2);
        else switch (i >> 14) {
        case 0: if (c == 3) return 0; v = p16(q + 4); break;
        case 1: if (c == 3) return 0; v = average(p16(q), p16(q + 2), 1, 1, 1); break;
        case 2: v = p16(q + c * 2); break;
        default: v = c == 2 ? average(p16(q), p16(q + 2), 5, 3, 3) : average(p16(q), p16(q + 2), 3, 5, 3);
        }
        return (v & 0x7FFF) | 31 << 16;
    }
    case 6: c = t8(a + n); return (p16(base + (c & 7) * 2) & 0x7FFF) | c >> 3 << 16;
    case 7: c = t16(a + n * 2); return c >> 15 ? (c & 0x7FFF) | 31 << 16 : 0;
    }
    return 0x7FFF | 31 << 16;
}

/* ---- matrices: 20.12 fixed point, row vectors ---- */
typedef struct { s32 m[16]; } Mtx;
static const Mtx unit = {{4096, 0, 0, 0, 0, 4096, 0, 0, 0, 0, 4096, 0, 0, 0, 0, 4096}};
static Mtx proj, pos, vec, texm, proj_stack, tex_stack, pos_stack[32], vec_stack[32], clip __attribute__((aligned(16)));
static int mode, level, proj_level, clip_old = 1, clip_new = 1, box_result;      /* clip_new: worked out again since place() last took it */
static s32 test_pos[4]; static s16 test_vec[3];

static int affine(const Mtx *m) { return !(m->m[3] | m->m[7] | m->m[11]) && m->m[15] == 4096; }
static Mtx mul(const Mtx *a, const Mtx *b) {
    Mtx o;
    if (affine(a) && affine(b)) {               /* the usual case, with the same result as below */
        for (int r = 0; r < 4; r++) {
            const s32 *p = a->m + r * 4; s32 *q = o.m + r * 4;
            for (int c = 0; c < 3; c++) q[c] = (s32)(((s64)p[0] * b->m[c] + (s64)p[1] * b->m[4 + c] + (s64)p[2] * b->m[8 + c] + (r == 3 ? (s64)b->m[12 + c] << 12 : 0)) >> 12);
            q[3] = r == 3 ? 4096 : 0;
        }
        return o;
    }
    for (int r = 0; r < 4; r++) for (int c = 0; c < 4; c++) {
        s64 v = 0;
        for (int k = 0; k < 4; k++) v += (s64)a->m[r * 4 + k] * b->m[k * 4 + c];
        o.m[r * 4 + c] = (s32)(v >> 12);
    }
    return o;
}
static void apply(const Mtx *m, int load, int skip_vec) {       /* of vec only the first three rows are ever used */
    Mtx *t = mode == 0 ? &proj : mode == 3 ? &texm : &pos;
    *t = load ? *m : mul(m, t);
    if (mode == 2 && !skip_vec) vec = load ? *m : mul(m, &vec);
    clip_old = 1;
}
static const Mtx *clip_matrix(void) { if (clip_old) { clip = mul(&pos, &proj); clip_old = 0; clip_new = 1; } return &clip; }
static void transform(const s32 *v, s32 *o) {
    const Mtx *m = clip_matrix();
    for (int c = 0; c < 4; c++) o[c] = (s32)(((s64)v[0] * m->m[c] + (s64)v[1] * m->m[4 + c] + (s64)v[2] * m->m[8 + c] + (s64)m->m[12 + c] * 4096) >> 12);
}

/* ---- polygons ---- */
typedef struct { float x, y, z, w, a[5]; } Pt;              /* screen position, depth, w, s, t, r, g, b */
typedef struct { float p[4]; Pt pt; int outside; } __attribute__((aligned(16))) Vtx;      /* clip position; pt is ready once it is inside the view */
typedef struct { u32 attr, img, pl, first, n, order; int clear; float top, bottom; } Poly;
#define MAX_POLY 2048
#define MAX_PT 20480
typedef struct { Poly poly[MAX_POLY]; Pt pt[MAX_PT]; u32 polys, pts, swap; } List;
static List lists[2], *build = &lists[0], *show = &lists[1];

static u32 attr_next, attr, img, pl, viewport = 0xBFFF0000, prim, count, odd;
static Vtx held[4], *hold[4] = {&held[0], &held[1], &held[2], &held[3]};
static s32 v[3]; static s16 raw_st[2], st[2];
static u8 color[3], diffuse[3], ambient[3], specular[3], emission[3], light_color[4][3], shine_table[128];
static int use_table; static float light[4][3];

u32 gx_seen;
/* Vtx.outside: bit 0-2 x, y, z below -w; 3-5 above w; 6 behind the eye. */
#define FAR 32
static float side(const Vtx *q, int plane) { float c = q->p[plane >> 1]; return plane & 1 ? q->p[3] - c : q->p[3] + c; }
static void project(Vtx *q) {
    float vx = viewport & 255, vy = viewport >> 8 & 255, vw = (float)((int)(viewport >> 16 & 255) - vx + 1), vh = (float)((int)(viewport >> 24) - vy + 1), w = q->p[3], iw = 1 / w;
    q->pt.x = (float)(int)((q->p[0] + w) * vw * 0.5f * iw + vx + 0.01f);        /* never negative here */
    q->pt.y = 192 - (float)(int)((q->p[1] + w) * vh * 0.5f * iw + vy + 0.01f);
    q->pt.z = (q->p[2] * iw + 1) * 8388607.5f; q->pt.w = w;
}
/* Cut off what is outside the view; returns the number of corners left. */
static int cut(const Vtx **in, int n, int crossed) {
    static Vtx b[2][12]; int cur = 0;
    for (int i = 0; i < n; i++) b[0][i] = *in[i];
    for (int plane = 0; plane < 6; plane++) {
        if (!(crossed >> ((plane & 1) * 3 + (plane >> 1)) & 1)) continue;
        Vtx *s = b[cur], *d = b[cur ^= 1]; int k = 0;
        for (int i = 0; i < n; i++) {
            const Vtx *a = &s[i], *c = &s[(i + 1) % n]; float da = side(a, plane), dc = side(c, plane);
            if (da >= 0) d[k++] = *a;
            if ((da >= 0) != (dc >= 0)) {
                float f = da / (da - dc); Vtx *o = &d[k++];
                for (int j = 0; j < 4; j++) o->p[j] = a->p[j] + (c->p[j] - a->p[j]) * f;
                for (int j = 0; j < 5; j++) o->pt.a[j] = a->pt.a[j] + (c->pt.a[j] - a->pt.a[j]) * f;
            }
        }
        if ((n = k) < 3) return 0;
    }
    for (int i = 0; i < n; i++) { Vtx *q = &b[cur][i]; if (q->p[3] <= 0) return 0; project(q); in[i] = q; }
    return n;
}
static void add_polygon(const Vtx **in, int n, int crossed) {
    if (crossed && !(n = cut(in, n, crossed & 64 ? 63 : crossed))) return;
    if (build->polys >= MAX_POLY || build->pts + n > MAX_PT) return;
    float area = 0, top = in[0]->pt.y, bottom = top;
    for (int i = 0; i < n; i++) {
        const Pt *a = &in[i]->pt, *c = &in[i + 1 < n ? i + 1 : 0]->pt; area += c->x * a->y - a->x * c->y;
        if (a->y < top) top = a->y;
        if (a->y > bottom) bottom = a->y;
    }
    if (area == 0 || !(attr >> (area > 0 ? 7 : 6) & 1)) return;     /* counter-clockwise on screen is the front */
    Pt *o = build->pt + build->pts; Poly *p = build->poly + build->polys;
    for (int i = 0; i < n; i++) o[i] = in[i]->pt;
    u32 fmt = img >> 26 & 7, alpha = attr >> 16 & 31;
    p->attr = attr; p->img = img; p->pl = pl; p->first = build->pts; p->n = n; p->order = build->polys; p->top = top; p->bottom = bottom;
    p->clear = (alpha && alpha < 31) || ((fmt == 1 || fmt == 6) && (attr >> 4 & 3) != 1) || (attr >> 4 & 3) == 3;
    gx_seen |= 1u << (attr >> 4 & 3) | (attr >> 14 & 1) << 4 | (attr >> 15 & !p->clear) << 5 | (u32)!alpha << 6;
    build->polys++; build->pts += n;
}
/* Most polygons of a frame are wholly beyond one side of the view, or cross the far plane, which hides them. */
static inline void polygon(const Vtx *v0, const Vtx *v1, const Vtx *v2, const Vtx *v3) {
    int any = v0->outside | v1->outside | v2->outside, all = v0->outside & v1->outside & v2->outside;
    if (v3) { any |= v3->outside; all &= v3->outside; }
    if (all || (any & FAR && !(attr >> 12 & 1))) return;
    const Vtx *in[12]; in[0] = v0; in[1] = v1; in[2] = v2; in[3] = v3;
    add_polygon(in, v3 ? 4 : 3, any);
}
/* The current vertex: clip position, sides of the view it is beyond and, when inside, its place on the screen. */
static void place(Vtx *o) {
#ifdef __psp__
    /* Vector unit: M100 clip matrix; C200 half the view's size and its corner; C210 constants. Nothing else in this thread uses it. */
    static u32 view_in = 1; static const float fixed[4] __attribute__((aligned(16))) = {192, 1, 8388607.5f, 0};
    if (clip_old || clip_new) {
        const Mtx *m = clip_matrix(); clip_new = 0;
        __asm__ volatile ("lv.q C100, 0(%0)\n lv.q C110, 16(%0)\n lv.q C120, 32(%0)\n lv.q C130, 48(%0)\n"
            "vi2f.q C100, C100, 12\n vi2f.q C110, C110, 12\n vi2f.q C120, C120, 12\n vi2f.q C130, C130, 0" : : "r"(m), "m"(*m));
    }
    if (viewport != view_in) {
        float vx = viewport & 255, vy = viewport >> 8 & 255; view_in = viewport;
        float t[4] __attribute__((aligned(16))) = {((float)(viewport >> 16 & 255) - vx + 1) / 2, ((float)(viewport >> 24) - vy + 1) / 2, vx + 0.01f, vy + 0.01f};
        __asm__ volatile ("lv.q C200, 0(%0)\n lv.q C210, 0(%1)" : : "r"(t), "r"(fixed), "m"(t), "m"(fixed));
    }
    u32 low, high;
    __asm__ volatile (
        "lv.s S000, 0(%2)\n lv.s S001, 4(%2)\n lv.s S002, 8(%2)\n vi2f.t C000, C000, 0\n"
        "vhtfm4.q C010, E100, C000\n sv.q C010, 0(%3)\n"
        "vcmp.q LT, C010, C010[-w,-w,-w,-w]\n mfvc %0, $131\n vcmp.q GT, C010, C010[w,w,w,w]\n mfvc %1, $131\n"
        "vrcp.s S030, S013\n"
        "vadd.q C020, C010, C010[w,w,w,w]\n vscl.p C020, C020, S030\n vmul.p C020, C020, C200\n vadd.p C020, C020, C202\n"
        "vf2iz.p C020, C020, 0\n vi2f.p C020, C020, 0\n vsub.s S021, S210, S021\n"
        "vmul.s S022, S012, S030\n vadd.s S022, S022, S211\n vmul.s S022, S022, S212\n vmov.s S023, S013\n"
        "sv.q C020, 16(%3)" : "=&r"(low), "=&r"(high) : "r"(v), "r"(o), "m"(v) : "memory");
    o->outside = (low & 7) | (high & 7) << 3 | (o->p[3] <= 0) << 6;
#else
    s32 c[4];
    transform(v, c);
    for (int k = 0; k < 4; k++) o->p[k] = (float)c[k];
    int out = 0;
    for (int k = 0; k < 3; k++) out |= (o->p[k] < -o->p[3]) << k | (o->p[k] > o->p[3]) << (3 + k);
    o->outside = o->p[3] > 0 ? out : out | 64;
    if (!o->outside) project(o);
#endif
}
int gx_drop; static int dropped;
/* The library's "draw this model" (r0 the model), called for a picture that is left out: put off, unless
   the game hooked a function of its own into it (+0x20) or has the results kept (flag 1).
   The world map's hook only colours the paths while they are drawn. */
static int map_hook(u32 a) { return a == 0x20D24B0 && rd32(a) == 0xE1A01000 && rd32(a + 4) == 0xE5910004; }
static u32 put_off[64], put_off_n, catching_up;
int skip_model(CPU *c) {
    u32 m = c->r[0];
    if (!gx_drop || catching_up || put_off_n == 64 || rd32(m) & 1 || (rd32(m + 0x20) && !map_hook(rd32(m + 0x20)))) return 0;
    put_off[put_off_n++] = m;
    dropped = 1; c->pc = c->r[14] & 1 ? c->r[14] : c->r[14] & ~3u;
    return 1;
}
/* The game asks where a part of a model (r0 its list of parts) has just been drawn, to use it in the game: draw it now if it was put off. */
void auto0_01ff8e44(CPU *c, u32 entry);
int late_model(CPU *c) {
    u32 i = put_off_n;
    while (i && rd32(put_off[i - 1] + 4) + 0x40 != c->r[0]) i--;
    if (!i) return 0;
    CPU was = *c; int drop = gx_drop, d = dropped;
    u32 dma = rd32(0x2085714), busy = rd32(0x2092BB4);
    wr32(0x2085714, 0xFFFFFFFF); wr32(0x2092BB4, 0);      /* the library's DMA channel (none: it copies by itself) and "a DMA is running": no interrupt will end one here */
    c->r[0] = put_off[i - 1]; c->r[14] = 0x2019744; c->budget = 1 << 28; c->mode |= 0x80;      /* in one go, no interrupts */
    put_off[i - 1] = put_off[--put_off_n];
    catching_up = 1; gx_drop = 1; auto0_01ff8e44(c, 0x1ff8e44); catching_up = 0; gx_drop = drop; dropped = d;
    if (c->pc != 0x2019744) printf("late model stopped at %x\n", c->pc);
    wr32(0x2085714, dma); wr32(0x2092BB4, busy);
    *c = was; check_irq();
    return 0;
}
static void vertex(void) {
    if (gx_drop) { dropped = 1; return; }
    Vtx *o = hold[count];
    if (img >> 30 == 3)
        for (int k = 0; k < 2; k++) st[k] = (s16)((((s64)v[0] * texm.m[k] + (s64)v[1] * texm.m[4 + k] + (s64)v[2] * texm.m[8 + k]) >> 24) + raw_st[k]);
    place(o);
    o->pt.a[0] = st[0] / 16.0f; o->pt.a[1] = st[1] / 16.0f;
    for (int k = 0; k < 3; k++) o->pt.a[2 + k] = color[k];
    count++;
    #define SWAP(i, j) do { Vtx *t_ = hold[i]; hold[i] = hold[j]; hold[j] = t_; } while (0)
    if (prim == 0 && count == 3) { polygon(hold[0], hold[1], hold[2], 0); count = 0; }
    else if (prim == 1 && count == 4) { polygon(hold[0], hold[1], hold[2], hold[3]); count = 0; }
    else if (prim == 2 && count == 3) {             /* every other strip triangle is wound the other way */
        polygon(hold[odd], hold[!odd], hold[2], 0);
        SWAP(0, 1); SWAP(1, 2); odd ^= 1; count = 2;
    } else if (prim == 3 && count == 4) {
        polygon(hold[0], hold[1], hold[3], hold[2]);
        SWAP(0, 2); SWAP(1, 3); count = 2;
    }
}
static s32 sx10(u32 x) { return (s32)(x << 22) >> 22; }
static void rgb(u8 *o, u32 c) { o[0] = c & 31; o[1] = c >> 5 & 31; o[2] = c >> 10 & 31; }
static void normal(u32 p) {
    s32 n[3] = {sx10(p), sx10(p >> 10), sx10(p >> 20)}; float t[3], c[3];
    if (img >> 30 == 2)
        for (int k = 0; k < 2; k++) st[k] = (s16)((((s64)n[0] * texm.m[k] + (s64)n[1] * texm.m[4 + k] + (s64)n[2] * texm.m[8 + k]) >> 21) + raw_st[k]);
    for (int k = 0; k < 3; k++) { t[k] = ((float)n[0] * vec.m[k] + (float)n[1] * vec.m[4 + k] + (float)n[2] * vec.m[8 + k]) / (512.0f * 4096); c[k] = emission[k]; }
    for (int i = 0; i < 4; i++) {
        if (!(attr >> i & 1)) continue;
        const float *l = light[i];
        float d = -(l[0] * t[0] + l[1] * t[1] + l[2] * t[2]), h = -(l[0] * t[0] + l[1] * t[1] + (l[2] - 1) * t[2]) / 2, s = h > 0 ? 2 * h * h - 1 : 0;
        d = d < 0 ? 0 : d > 1 ? 1 : d; s = s < 0 ? 0 : s > 1 ? 1 : s;
        if (use_table) s = shine_table[(int)(s * 127)] / 256.0f;
        for (int k = 0; k < 3; k++) c[k] += light_color[i][k] * (diffuse[k] * d + specular[k] * s + ambient[k]) / 32;
    }
    for (int k = 0; k < 3; k++) color[k] = c[k] > 31 ? 31 : (u8)c[k];
}
static void box_test(const u32 *p) {
    s32 a[3] = {(s16)p[0], (s16)(p[0] >> 16), (s16)p[1]}, d[3] = {(s16)(p[1] >> 16), (s16)p[2], (s16)(p[2] >> 16)};
    int all = 63;
    for (int i = 0; i < 8; i++) {
        s32 q[3], c[4]; int out = 0;
        for (int k = 0; k < 3; k++) q[k] = (s16)(a[k] + (i >> k & 1 ? d[k] : 0));
        transform(q, c);
        for (int k = 0; k < 3; k++) out |= (c[k] < -c[3]) << 2 * k | (c[k] > c[3]) << (2 * k + 1);
        all &= out;
    }
    box_result = !all;
}

static const u8 params[128] = {
    [0x10] = 1, 0, 1, 1, 1, 0, 16, 12, 16, 12, 9, 3, 3, [0x20] = 1, 1, 1, 2, 1, 1, 1, 1, 1, 1, 1, 1,
    [0x30] = 1, 1, 1, 1, 32, [0x40] = 1, 0, [0x50] = 1, [0x60] = 1, [0x70] = 3, 2, 1};
static void rare(u32 cmd, const u32 *p) {
    Mtx m;
    switch (cmd) {
    case 0x10: mode = p[0] & 3; break;
    case 0x11:
        if (!mode) { proj_stack = proj; proj_level = 1; } else if (mode == 3) tex_stack = texm;
        else { pos_stack[level & 31] = pos; vec_stack[level & 31] = vec; level = (level + 1) & 63; }
        break;
    case 0x12:
        if (!mode) { proj = proj_stack; proj_level = 0; } else if (mode == 3) texm = tex_stack;
        else { level = (level - ((s32)(p[0] << 26) >> 26)) & 63; pos = pos_stack[level & 31]; vec = vec_stack[level & 31]; }
        clip_old = 1; break;
    case 0x13: if (!mode) proj_stack = proj; else if (mode == 3) tex_stack = texm; else { pos_stack[p[0] & 31] = pos; vec_stack[p[0] & 31] = vec; } break;
    case 0x14: if (!mode) proj = proj_stack; else if (mode == 3) texm = tex_stack; else { pos = pos_stack[p[0] & 31]; vec = vec_stack[p[0] & 31]; } clip_old = 1; break;
    case 0x15: apply(&unit, 1, 0); break;
    case 0x16: case 0x18: memcpy(m.m, p, 64); apply(&m, cmd == 0x16, 0); break;
    case 0x17: case 0x19: m = unit; for (int i = 0; i < 12; i++) m.m[i / 3 * 4 + i % 3] = (s32)p[i]; apply(&m, cmd == 0x17, 0); break;
    case 0x1A: m = unit; for (int i = 0; i < 9; i++) m.m[i / 3 * 4 + i % 3] = (s32)p[i]; apply(&m, 0, 0); break;
    case 0x1B: {                                /* scales three rows */
        Mtx *t = mode == 0 ? &proj : mode == 3 ? &texm : &pos; clip_old = 1;
        for (int i = 0; i < 12; i++) t->m[i] = (s32)((s64)t->m[i] * (s32)p[i >> 2] >> 12);
        break;
    }
    case 0x1C: m = unit; for (int i = 0; i < 3; i++) m.m[12 + i] = (s32)p[i]; apply(&m, 0, 1); break;
    case 0x21: if (!gx_drop) normal(p[0]); break;
    case 0x29: attr_next = p[0]; break;
    case 0x2A: img = p[0]; break;
    case 0x2B: pl = p[0]; break;
    case 0x30: rgb(diffuse, p[0]); rgb(ambient, p[0] >> 16); if (p[0] >> 15 & 1) rgb(color, p[0]); break;
    case 0x31: rgb(specular, p[0]); rgb(emission, p[0] >> 16); use_table = p[0] >> 15 & 1; break;
    case 0x32: {
        float l[3] = {sx10(p[0]) / 512.0f, sx10(p[0] >> 10) / 512.0f, sx10(p[0] >> 20) / 512.0f};
        for (int k = 0; k < 3; k++) light[p[0] >> 30][k] = (l[0] * vec.m[k] + l[1] * vec.m[4 + k] + l[2] * vec.m[8 + k]) / 4096;
        break;
    }
    case 0x33: rgb(light_color[p[0] >> 30], p[0]); break;
    case 0x34: memcpy(shine_table, p, 128); break;
    case 0x40: prim = p[0] & 3; count = odd = 0; attr = attr_next; break;
    case 0x50: {
        if (!dropped) { List *t = show; build->swap = p[0]; show = build; build = t; }
        build->polys = build->pts = 0; dropped = 0; put_off_n = 0;
        gx_swaps++; break;
    }
    case 0x60: viewport = p[0]; break;
    case 0x70: box_test(p); break;
    case 0x71: v[0] = (s16)p[0]; v[1] = (s16)(p[0] >> 16); v[2] = (s16)p[1]; transform(v, test_pos); break;
    case 0x72: for (int k = 0; k < 3; k++) test_vec[k] = (s16)((sx10(p[0]) * vec.m[k] + sx10(p[0] >> 10) * vec.m[4 + k] + sx10(p[0] >> 20) * vec.m[8 + k]) >> 9); break;
    }
}

/* The few that come by the thousand. */
static inline void run(u32 cmd, const u32 *p) {
    switch (cmd) {
    case 0: break;
    case 0x20: rgb(color, p[0]); break;
    case 0x22:
        raw_st[0] = st[0] = (s16)p[0]; raw_st[1] = st[1] = (s16)(p[0] >> 16);
        if (img >> 30 == 1) for (int k = 0; k < 2; k++) st[k] = (s16)(((s64)raw_st[0] * texm.m[k] + (s64)raw_st[1] * texm.m[4 + k] + texm.m[8 + k] + texm.m[12 + k]) >> 12);
        break;
    case 0x23: v[0] = (s16)p[0]; v[1] = (s16)(p[0] >> 16); v[2] = (s16)p[1]; vertex(); break;
    case 0x24: for (int k = 0; k < 3; k++) v[k] = sx10(p[0] >> 10 * k) * 64; vertex(); break;
    case 0x25: v[0] = (s16)p[0]; v[1] = (s16)(p[0] >> 16); vertex(); break;
    case 0x26: v[0] = (s16)p[0]; v[2] = (s16)(p[0] >> 16); vertex(); break;
    case 0x27: v[1] = (s16)p[0]; v[2] = (s16)(p[0] >> 16); vertex(); break;
    case 0x28: for (int k = 0; k < 3; k++) v[k] = (s16)(v[k] + sx10(p[0] >> 10 * k)); vertex(); break;
    default: rare(cmd, p);
    }
}

static u32 packed, left, got, fifo[32];      /* packed commands sent to the queue register */
/* For a picture that is left out: words used by commands that then change nothing (colours, corners, vertices); 64: must run. */
static u8 idle[256];
void gx_queue(const u32 *w, u32 n) {
    gx_words += n;
    if (gx_drop && !left && n > 1) {
        if (!idle[1]) { memset(idle, 64, sizeof idle); idle[0] = idle[0x41] = 0; idle[0x20] = idle[0x21] = idle[0x22] = 1; for (int i = 0x23; i < 0x29; i++) idle[i] = params[i]; }
        for (u32 k; n && (k = idle[*w & 0xFF] + idle[*w >> 8 & 0xFF] + idle[*w >> 16 & 0xFF] + idle[*w >> 24]) < 64 && k < n; w += k + 1, n -= k + 1) dropped = 1;
    }
    while (n) {
        if (!left) { packed = *w++; n--; left = 4; got = 0; }
        while (left) {
            u32 cmd = packed & 0xFF, need = params[cmd & 0x7F];
            if (!got && need <= n) { run(cmd, w); w += need; n -= need; }       /* all here: no copy */
            else {
                while (n && got < need) { fifo[got++] = *w++; n--; }
                if (got < need) return;
                run(cmd, fifo); got = 0;
            }
            packed >>= 8; left--;
            if (!packed) left = 0;
        }
    }
}
void gx_write(u32 o, u32 w) {
    static u32 buf[32], have, direct = 0x100;             /* parameters sent to one command register */
    if (o < 0x440) { gx_queue(&w, 1); return; }
    gx_words++;
    u32 cmd = (o - 0x400) >> 2 & 0x7F;
    if (cmd != direct) { direct = cmd; have = 0; }
    buf[have++] = w;
    if (have >= params[cmd]) { have = 0; run(cmd, buf); }
}
u32 gx_read(u32 o) {
    if (o == 0x600) return 0x06000000 | (level & 31) << 8 | proj_level << 13 | box_result << 1;      /* idle and empty */
    if (o == 0x604) return build->polys | build->pts << 16;
    if (o >= 0x620 && o < 0x630) return (u32)test_pos[o >> 2 & 3];
    if (o == 0x630) return (u16)test_vec[0] | (u32)(u16)test_vec[1] << 16;
    if (o == 0x634) return (u16)test_vec[2];
    if (o >= 0x640 && o < 0x680) return (u32)clip_matrix()->m[(o - 0x640) >> 2];
    if (o >= 0x680 && o < 0x6A4) { u32 i = (o - 0x680) >> 2; return (u32)vec.m[i / 3 * 4 + i % 3]; }
    return IO32(o);
}

/* ---- painter ---- */
static int by_y(const void *a, const void *b) {
    const Poly *p = *(Poly *const *)a, *q = *(Poly *const *)b;
    if (p->bottom != q->bottom) return p->bottom < q->bottom ? -1 : 1;
    if (p->top != q->top) return p->top < q->top ? -1 : 1;
    return p->order < q->order ? -1 : 1;
}
/* Solid polygons first, as they came; then the see-through ones, by height unless the game sorts them itself. */
static Poly *order[MAX_POLY];
static void arrange(void) {
    u32 n = show->polys, k = 0, solid;
    for (u32 i = 0; i < n; i++) if (!show->poly[i].clear) order[k++] = &show->poly[i];
    solid = k;
    for (u32 i = 0; i < n; i++) if (show->poly[i].clear) order[k++] = &show->poly[i];
    if (!(show->swap & 1)) qsort(order + solid, n - solid, sizeof *order, by_y);
}
#ifdef __psp__
#include "../psp/ge.c"
#else
void gx_finish(void) {}
void gx_expand(int line) {}
typedef struct { float z; u8 c[3], a, id, clear_id, fog, stencil; } Px;     /* 6-bit colours */
static Px px[192][256];

static inline u32 up6(u32 c) { return c ? c * 2 + 1 : 0; }

static void paint(const Poly *p, u32 disp) {
    struct { float x, y, z, iw, a[5]; } q[12];            /* attributes / w run evenly over the screen */
    for (u32 i = 0; i < p->n; i++) { const Pt *s = &show->pt[p->first + i]; q[i].x = s->x; q[i].y = s->y; q[i].z = s->z; q[i].iw = 1 / s->w; for (int j = 0; j < 5; j++) q[i].a[j] = s->a[j] * q[i].iw; }
    u32 kind = p->attr >> 4 & 3, id = p->attr >> 24 & 63, pa = p->attr >> 16 & 31, textured = disp & 1 && p->img >> 26 & 7;
    u32 ref = disp >> 2 & 1 ? IO16(0x340) & 31 : 0;
    int wbuf = show->swap >> 1 & 1, equal = p->attr >> 14 & 1, mask = kind == 3 && !id;
    if (!pa) return;
    static int last_mask;
    if (mask && !last_mask) for (int y = 0; y < 192; y++) for (int x = 0; x < 256; x++) px[y][x].stencil = 0;
    last_mask = mask;
    int y0 = p->top < 0 ? 0 : (int)p->top, y1 = p->bottom > 192 ? 192 : (int)p->bottom;
    for (int y = y0; y < y1; y++) {
        float yc = y + 0.5f, e[2][8]; int k = 0;            /* x, z, 1/w, attributes at both ends */
        for (u32 i = 0; i < p->n && k < 2; i++) {
            const Pt *a = (const Pt *)&q[i], *b = (const Pt *)&q[(i + 1) % p->n];
            if ((a->y <= yc) == (b->y <= yc)) continue;
            float f = (yc - a->y) / (b->y - a->y);
            for (int j = 0; j < 8; j++) { float s = ((const float *)a)[j < 1 ? 0 : j + 1], t = ((const float *)b)[j < 1 ? 0 : j + 1]; e[k][j] = s + (t - s) * f; }
            k++;
        }
        if (k < 2) continue;
        const float *l = e[e[0][0] > e[1][0]], *r = e[!(e[0][0] > e[1][0])];
        int x0 = (int)ceilf(l[0] - 0.5f), x1 = (int)ceilf(r[0] - 0.5f);
        if (x0 < 0) x0 = 0;
        if (x1 > 256) x1 = 256;
        if (x0 >= x1) continue;
        float g[8], d[8], inv = 1 / (r[0] - l[0]), at = x0 + 0.5f - l[0];
        for (int j = 1; j < 8; j++) { d[j] = (r[j] - l[j]) * inv; g[j] = l[j] + d[j] * at; }
        for (int x = x0; x < x1; x++, g[1] += d[1], g[2] += d[2], g[3] += d[3], g[4] += d[4], g[5] += d[5], g[6] += d[6], g[7] += d[7]) {
            Px *o = &px[y][x];
            float w = 1 / g[2], z = wbuf ? w : g[1];
            int pass = equal ? fabsf(z - o->z) <= (wbuf ? 255 : 512) : z < o->z;
            if (mask) { if (!pass) o->stencil = 1; continue; }
            if (!pass) continue;
            if (kind == 3 && (!o->stencil || o->id == id)) continue;
            u32 c[3], a = pa;
            for (int j = 0; j < 3; j++) { int t = (int)(g[5 + j] * w + 0.01f); c[j] = up6(t < 0 ? 0 : t > 31 ? 31 : t); }
            u32 toon = 0;
            if (kind == 2) {
                toon = IO16(0x380 + (c[0] >> 1) * 2);
                if (disp & 2) c[1] = c[2] = c[0]; else for (int j = 0; j < 3; j++) c[j] = up6(toon >> 5 * j & 31);
            }
            if (textured) {
                u32 t = texel(p->img, p->pl, (int)floorf(g[3] * w + 0.001f), (int)floorf(g[4] * w + 0.001f)), ta = t >> 16;
                if (kind == 1) for (int j = 0; j < 3; j++) c[j] = (up6(t >> 5 * j & 31) * (ta + 1) + c[j] * (31 - ta)) >> 5;
                else {
                    a = ((ta + 1) * (pa + 1) - 1) >> 5;
                    for (int j = 0; j < 3; j++) c[j] = ((up6(t >> 5 * j & 31) + 1) * (c[j] + 1) - 1) >> 6;
                }
            }
            if (kind == 2 && disp & 2) for (int j = 0; j < 3; j++) { c[j] += up6(toon >> 5 * j & 31); if (c[j] > 63) c[j] = 63; }
            if (!a || a <= ref) continue;
            if (a == 31) { o->id = (u8)id; o->clear_id = 255; o->fog = p->attr >> 15 & 1; o->z = z; }
            else {
                if (o->clear_id == id) continue;
                o->clear_id = (u8)id; o->fog &= p->attr >> 15 & 1;
                if (p->attr >> 11 & 1) o->z = z;
                if (disp >> 3 & 1 && o->a) { for (int j = 0; j < 3; j++) c[j] = (c[j] * (a + 1) + o->c[j] * (31 - a)) >> 5; if (o->a > a) a = o->a; }
            }
            o->c[0] = (u8)c[0]; o->c[1] = (u8)c[1]; o->c[2] = (u8)c[2]; o->a = (u8)a;
        }
    }
}

static void edges(void) {
    for (int y = 0; y < 192; y++) for (int x = 0; x < 256; x++) {
        Px *o = &px[y][x];
        if (o->a != 31 || o->clear_id != 255) continue;
        for (int k = 0; k < 4; k++) {
            int nx = x + (k == 0) - (k == 1), ny = y + (k == 2) - (k == 3);
            if (nx < 0 || ny < 0 || nx > 255 || ny > 191) continue;
            if (px[ny][nx].id != o->id && o->z < px[ny][nx].z) { u32 c = IO16(0x330 + (o->id >> 3) * 2); for (int j = 0; j < 3; j++) o->c[j] = (u8)up6(c >> 5 * j & 31); break; }
        }
    }
}
static void fog(u32 disp) {
    u32 fc = IO32(0x358), off = (IO16(0x35C) & 0x7FFF) * 0x200, sh = disp >> 8 & 15;
    for (int y = 0; y < 192; y++) for (int x = 0; x < 256; x++) {
        Px *o = &px[y][x];
        if (!o->fog) continue;
        u32 z = o->z > 16777215 ? 16777215 : (u32)o->z, i = 0, f = 0;
        if (z >= off) { u64 q = (u64)((z - off) >> 2) << sh; i = (u32)(q >> 17 > 32 ? 32 : q >> 17); f = i == 32 ? 0 : (u32)q & 0x1FFFF; }
        u32 a = io[0x360 + (i ? i - 1 : 0)] & 127, b = io[0x360 + (i > 31 ? 31 : i)] & 127, n = (u32)(((u64)a * (0x20000 - f) + (u64)b * f) >> 17);
        if (n == 127) n = 128;
        if (!(disp >> 6 & 1)) for (int j = 0; j < 3; j++) o->c[j] = (u8)((up6(fc >> 5 * j & 31) * n + o->c[j] * (128 - n)) >> 7);
        o->a = (u8)(((fc >> 16 & 31) * n + o->a * (128 - n)) >> 7);
    }
}

/* Once per frame, after the game has had its vertical blank to load textures. */
void gx_render(void) {
    u32 disp = IO16(0x60), cc = IO32(0x350), n = show->polys;
    Px back = {.z = (IO16(0x354) & 0x7FFF) * 512.0f + 511, .c = {up6(cc & 31), up6(cc >> 5 & 31), up6(cc >> 10 & 31)}, .a = cc >> 16 & 31, .id = cc >> 24 & 63, .clear_id = 255, .fog = cc >> 15 & 1};
    for (int x = 0; x < 256; x++) px[0][x] = back;
    for (int y = 1; y < 192; y++) memcpy(px[y], px[0], sizeof px[0]);
    arrange();
    for (u32 i = 0; i < n; i++) paint(order[i], disp);
    if (disp >> 5 & 1) edges();
    if (disp >> 7 & 1) fog(disp);
    for (int y = 0; y < 192; y++) for (int x = 0; x < 256; x++) { const Px *o = &px[y][x]; gx_pixels[y][x] = o->c[0] >> 1 | o->c[1] >> 1 << 5 | o->c[2] >> 1 << 10 | (u32)o->a << 16; }
    for (int y = 0; y < 192; y++) {
        Row *r = &gx_row[y]; const u32 *l = gx_pixels[y]; r->from = 0; r->to = 256; r->soft = 0; r->solid = 1;
        while (r->from < 256 && !(l[r->from] >> 16)) r->from++;
        while (r->to > r->from && !(l[r->to - 1] >> 16)) r->to--;
        for (int x = r->from; x < r->to; x++) if (l[x] >> 16 && l[x] >> 16 < 31) r->soft = 1;
        for (int x = 0; x < 256; x++) { gx_flat[y][x] = (u16)(l[x] & 0x7FFF); if (l[x] >> 16 != 31) r->solid = 0; }
    }
}
#endif
