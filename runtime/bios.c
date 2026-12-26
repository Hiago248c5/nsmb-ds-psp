/* CPU modes, CP15 and the BIOS calls the game uses. */
#include "nds.h"

static int bank_of(u32 mode) {
    switch (mode & 31) { case 0x11: return 1; case 0x12: return 2; case 0x13: return 3; case 0x17: return 4; case 0x1B: return 5; }
    return 0;
}
u32 get_cpsr(CPU *c) { return c->n << 31 | c->z << 30 | c->c << 29 | c->v << 28 | c->q << 27 | c->mode | (c->pc & 1) << 5; }
void set_cpsr(CPU *c, u32 v, u32 mask) {
    if (mask >> 24) { c->n = v >> 31; c->z = v >> 30 & 1; c->c = v >> 29 & 1; c->v = v >> 28 & 1; c->q = v >> 27 & 1; }
    if (!(mask & 0xFF)) return;
    int a = bank_of(c->mode), b = bank_of(v);
    if (a != b) {
        c->bank[a][0] = c->r[13]; c->bank[a][1] = c->r[14]; c->bank[a][2] = c->spsr;
        c->r[13] = c->bank[b][0]; c->r[14] = c->bank[b][1]; c->spsr = c->bank[b][2];
        if (a == 1 || b == 1)
            for (int i = 0; i < 5; i++) { c->fiq[a == 1][i] = c->r[8 + i]; c->r[8 + i] = c->fiq[b == 1][i]; }
    }
    c->mode = v & 0xDF;
    if (mask == 0xFFFFFFFFu) c->pc = v >> 5 & 1;      /* exception return: caller adds the address */
    check_irq();
}
void set_spsr(CPU *c, u32 v, u32 mask) { c->spsr = (c->spsr & ~mask) | (v & mask); }
u32 *user_reg(CPU *c, int n) {
    int b = bank_of(c->mode);
    if (b == 1 && n >= 8 && n < 13) return &c->fiq[0][n - 8];
    return b && (n == 13 || n == 14) ? &c->bank[0][n - 13] : &c->r[n];
}

static u32 cp15[0x8000];
void flush_dispatch(void);
u32 cp15_read(CPU *c, u32 op) { return op == 0x000 ? 0x41059461 : op == 0x001 ? 0x0F0D2112 : cp15[op & 0x7FFF]; }
void cp15_write(CPU *c, u32 op, u32 v) {
    cp15[op & 0x7FFF] = v;
    if ((op & 0xFF0) == 0x750) flush_dispatch();               /* instruction cache invalidated: code was loaded */
    if (op == 0x704 || op == 0x782) { halted = 1; c->budget = 0; }
}

static u32 rd24(u32 a) { return rd8(a) | rd8(a + 1) << 8 | rd8(a + 2) << 16; }
/* Output goes out in halfwords, so it is valid for VRAM too. */
typedef struct { u32 a, n, half; } Out;
static void put(Out *o, u32 b) {
    if (o->a & 1) wr16(o->a - 1, o->half | b << 8); else o->half = b;
    o->a++; o->n++;
}
static u32 back(Out *o, u32 d) {
    u32 a = o->a - d;
    return (o->a & 1) && a == o->a - 1 ? o->half : rd8(a);
}
static void lz77(u32 s, u32 d) {
    u32 size = rd24(s + 1); Out o = {d}; s += 4;
    while (o.n < size) {
        u32 f = rd8(s++);
        for (int i = 0; i < 8 && o.n < size; i++, f <<= 1) {
            if (f & 0x80) {
                u32 p = rd8(s) << 8 | rd8(s + 1); s += 2;
                for (u32 k = (p >> 12) + 3; k && o.n < size; k--) put(&o, back(&o, (p & 0xFFF) + 1));
            } else put(&o, rd8(s++));
        }
    }
}
static void rle(u32 s, u32 d) {
    u32 size = rd24(s + 1); Out o = {d}; s += 4;
    while (o.n < size) {
        u32 f = rd8(s++), n = f & 0x80 ? (f & 127) + 3 : f + 1, b = f & 0x80 ? rd8(s++) : 0;
        while (n-- && o.n < size) put(&o, f & 0x80 ? b : rd8(s++));
    }
}
static u32 isqrt64(u64 v) { u64 r = 0, b = 1ull << 62; while (b > v) b >>= 2; while (b) { if (v >= r + b) { v -= r + b; r = r >> 1 | b; r = (r & ~b) + b; } else r >>= 1; b >>= 2; } return (u32)r; }
void swi(CPU *c, u32 n) {
    u32 *r = c->r;
    switch (n) {
    case 3: c->budget -= (s32)r[0] / 16; break;
    case 4: case 5: case 6: halted = 1; c->budget = 0; break;
    case 9: {
        s32 a = (s32)r[0], b = (s32)r[1];
        if (!b) die("division by zero in SWI 9", c->r[14]);
        s64 q = (s64)a / b; r[0] = (u32)q; r[1] = (u32)((s64)a % b); r[3] = (u32)(q < 0 ? -q : q); break; }
    case 11: case 12: {
        u32 s = r[0], d = r[1], k = r[2] & 0x1FFFFF, fill = r[2] >> 24 & 1, w = n == 12 || r[2] >> 26 & 1;
        if (n == 12) k = (k + 7) & ~7u;
        for (; k; k--) { if (w) { wr32(d, rd32a(s)); d += 4; s += fill ? 0 : 4; } else { wr16(d, rd16(s)); d += 2; s += fill ? 0 : 2; } }
        break; }
    case 13: r[0] = isqrt64(r[0]); break;
    case 14: { u32 v = r[0] & 0xFFFF; for (u32 i = 0; i < r[2]; i += 2) { v ^= rd16(r[1] + i); for (int k = 0; k < 16; k++) v = v & 1 ? v >> 1 ^ 0xA001 : v >> 1; } r[0] = v; break; }
    case 15: r[0] = 0; break;
    case 17: case 18: lz77(r[0], r[1]); break;
    case 20: case 21: rle(r[0], r[1]); break;
    default: die("BIOS call not implemented", n);
    }
}
