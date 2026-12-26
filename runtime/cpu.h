/* CPU state and helpers used by the generated code. */
#ifndef CPU_H
#define CPU_H
#include <stdint.h>
typedef uint8_t u8; typedef uint16_t u16; typedef uint32_t u32; typedef uint64_t u64;
typedef int8_t s8; typedef int16_t s16; typedef int32_t s32; typedef int64_t s64;

typedef struct CPU {
    u32 r[16];
    u32 n, z, c, v, q;      /* each 0 or 1 */
    u32 pc;                 /* next address; bit 0 = Thumb */
    u32 mode;               /* CPSR bits 0-7, T bit excluded */
    u32 spsr;
    s32 budget;             /* runs out at loop heads so events can be served */
    u32 bank[6][3];         /* r13, r14, spsr by mode */
    u32 fiq[2][5];          /* r8-r12, user and FIQ */
} CPU;
typedef void (*Fn)(CPU *c, u32 entry);

extern u8 main_ram[0x400000] __attribute__((aligned(64)));
u32 slow_read(u32 a, int size);
void slow_write(u32 a, u32 v, int size);
void call_indirect(CPU *c, u32 target);
u32 get_cpsr(CPU *c);
void set_cpsr(CPU *c, u32 v, u32 mask);
void set_spsr(CPU *c, u32 v, u32 mask);
void swi(CPU *c, u32 n);
u32 cp15_read(CPU *c, u32 op);
void cp15_write(CPU *c, u32 op, u32 v);
void undefined_insn(CPU *c, u32 a, u32 w);
u32 *user_reg(CPU *c, int n);

/* The fast memory with the stack covers a piece of main memory that the game leaves alone, also through its mirrors, so both are one array. */
#define DTCM_BASE 0x027E0000u
#define IS_MAIN(a) ((a) >> 24 == 2)
#define P32(p) (*(u32 __attribute__((may_alias)) *)(p))
#define P16(p) (*(u16 __attribute__((may_alias)) *)(p))
#define STACK(a) (main_ram + ((a) & 0x3FFFFF))
int send_words(CPU *c);
static inline u32 ror(u32 x, u32 n) { n &= 31; return n ? x >> n | x << (32 - n) : x; }
#ifdef INLINE_MEM
/* For the code that runs all the time: main memory, aligned, in place; the rest through a call. */
#define MEM static inline __attribute__((always_inline))
#define NEAR(a, low) __builtin_expect(!(((a) ^ 0x02000000u) & (0xFF000000u | (low))), 1)
u32 far8(u32 a); u32 far16(u32 a); u32 far32(u32 a); void farw8(u32 a, u32 v); void farw16(u32 a, u32 v); void farw32(u32 a, u32 v);
MEM u32 rd8(u32 a) { return NEAR(a, 0) ? *STACK(a) : far8(a); }
MEM u32 rd16(u32 a) { return NEAR(a, 1) ? P16(STACK(a)) : far16(a); }
MEM u32 rd32a(u32 a) { a &= ~3u; return NEAR(a, 0) ? P32(STACK(a)) : far32(a); }
MEM u32 rd32(u32 a) { return NEAR(a, 3) ? P32(STACK(a)) : far32(a); }
MEM void wr8(u32 a, u32 v) { if (NEAR(a, 0)) *STACK(a) = (u8)v; else farw8(a, v); }
MEM void wr16(u32 a, u32 v) { if (NEAR(a, 1)) P16(STACK(a)) = (u16)v; else farw16(a, v); }
MEM void wr32(u32 a, u32 v) { if (NEAR(a, 3)) P32(STACK(a)) = v; else farw32(a, v); }
#else
static inline u32 rd8(u32 a) { return IS_MAIN(a) ? main_ram[a & 0x3FFFFF] : slow_read(a, 1); }
static inline u32 rd16(u32 a) { a &= ~1u; return IS_MAIN(a) ? P16(main_ram + (a & 0x3FFFFF)) : slow_read(a, 2); }
static inline u32 rd32a(u32 a) { a &= ~3u; return IS_MAIN(a) ? P32(main_ram + (a & 0x3FFFFF)) : slow_read(a, 4); }
static inline u32 rd32(u32 a) { return ror(rd32a(a), (a & 3) * 8); }
static inline void wr8(u32 a, u32 v) { if (IS_MAIN(a)) main_ram[a & 0x3FFFFF] = (u8)v; else slow_write(a, v & 0xFF, 1); }
static inline void wr16(u32 a, u32 v) { a &= ~1u; if (IS_MAIN(a)) P16(main_ram + (a & 0x3FFFFF)) = (u16)v; else slow_write(a, v & 0xFFFF, 2); }
static inline void wr32(u32 a, u32 v) { a &= ~3u; if (IS_MAIN(a)) P32(main_ram + (a & 0x3FFFFF)) = v; else slow_write(a, v, 4); }
#endif

/* Shifts by register: amount is 0-255. Carry helpers take the old carry. */
static inline u32 lsl_r(u32 x, u32 n) { return n < 32 ? x << n : 0; }
static inline u32 lsr_r(u32 x, u32 n) { return n < 32 ? x >> n : 0; }
static inline u32 asr_r(u32 x, u32 n) { return (u32)((s32)x >> (n < 32 ? n : 31)); }
static inline u32 lsl_c(u32 x, u32 n, u32 c) { return !n ? c : n > 32 ? 0 : x >> (32 - n) & 1; }
static inline u32 lsr_c(u32 x, u32 n, u32 c) { return !n ? c : n > 32 ? 0 : x >> (n - 1) & 1; }
static inline u32 asr_c(u32 x, u32 n, u32 c) { return !n ? c : x >> (n > 32 ? 31 : n - 1) & 1; }
static inline u32 ror_c(u32 x, u32 n, u32 c) { return !n ? c : x >> ((n - 1) & 31) & 1; }
static inline u32 sat(CPU *c, s64 v) {
    if (v > INT32_MAX) { c->q = 1; return INT32_MAX; }
    if (v < INT32_MIN) { c->q = 1; return (u32)INT32_MIN; }
    return (u32)v;
}
static inline u32 clz(u32 x) { return x ? (u32)__builtin_clz(x) : 32; }
#endif
