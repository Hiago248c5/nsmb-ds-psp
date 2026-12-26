/* nsmb.exe rom.nds : play in a window.
   nsmb.exe rom.nds frames [input script] : run without a window, then write build/screen.bmp. */
#include <stdlib.h>
#include <string.h>
#include "nds.h"

CPU cpu;
static struct { u32 a; Fn fn; } cache[4096];
void flush_dispatch(void) { memset(cache, 0xFF, sizeof cache); }

/* Everything tools/view2d.py needs to draw the 2D layers. */
static void dump_view(void) {
    static const u32 area[4][2] = {{0x06000000, 0x80000}, {0x06200000, 0x20000}, {0x06400000, 0x40000}, {0x06600000, 0x20000}};
    FILE *f = fopen("build/view.bin", "wb");
    if (!f) return;
    fwrite(io, 1, sizeof io, f); fwrite(pal, 1, sizeof pal, f); fwrite(oam, 1, sizeof oam, f); fwrite(vram, 1, sizeof vram, f);
    for (int i = 0; i < 4; i++) for (u32 a = 0; a < area[i][1]; a += 4) { u32 v = slow_read(area[i][0] + a, 4); fwrite(&v, 4, 1, f); }
    fwrite(&gx_words, 4, 1, f); fwrite(&gx_swaps, 4, 1, f);
    fclose(f);
}

void write_bmp(const char *name) {
    u32 h[13] = {54 + 256 * 384 * 4, 0, 54, 40, 256, (u32)-384, 1 | 32 << 16, 0, 256 * 384 * 4};
    FILE *f = fopen(name, "wb");
    if (!f) return;
    fwrite("BM", 1, 2, f); fwrite(h, 4, 13, f); for (int i = 0; i < 256 * 384; i++) { u32 c = ((u16 *)screen)[i]; c = (c & 31) << 19 | (c & 0x3E0) << 6 | (c >> 10 & 31) << 3; c |= c >> 5 & 0x070707; fwrite(&c, 4, 1, f); }
    fclose(f);
}

u32 draw_from;
static u32 trail[64], trail_n;
void die(const char *why, u32 a) {
    printf("STOP frame %u: %s: %08x\n pc=%08x mode=%02x\n", frame, why, a, cpu.pc, cpu.mode);
    for (int i = 0; i < 16; i++) printf(" r%d=%08x%s", i, cpu.r[i], i % 8 == 7 ? "\n" : "");
    printf(" last lookups:");
    for (int i = 16; i; i--) printf(" %08x", trail[(trail_n - i) & 63]);
    printf("\n stack %08x:", cpu.r[13]);
    if (IS_MAIN(cpu.r[13]))
        for (int i = 0; i < 80; i++) printf("%s%08x", i % 10 ? " " : "\n  ", rd32a(cpu.r[13] + 4 * i));
    printf("\n");
    FILE *f = fopen("build/ram.bin", "wb");      /* for tools that look at the stopped game */
    if (f) { fwrite(main_ram, 1, sizeof main_ram, f); fclose(f); }
    exit(1);
}
void bad_entry(CPU *c, u32 a) { die("function entered at an unknown point", a); }
void undefined_insn(CPU *c, u32 a, u32 w) { die("undefined instruction", a); }

static int loaded(const Module *m) {
    for (int i = 0; i < m->samples; i++) if (rd32a(m->sample[2 * i]) != m->sample[2 * i + 1]) return 0;
    return 1;
}
static Fn find(u32 a) {
    u32 h = (a >> 2 ^ a >> 14) & 4095;
    static u32 at_frame, lookups;
    trail[trail_n++ & 63] = a;
    if (at_frame != frame) { at_frame = frame; lookups = 0; }
    if (++lookups == 50000000) die("stuck: no new frame after 50 million lookups", a);
    if (cache[h].a == a) return cache[h].fn;
    for (int k = 0; k < module_count; k++) {
        const Module *m = &modules[k];
        if (a < m->base || a >= m->end || !m->count || !loaded(m)) continue;
        int lo = 0, hi = m->count;
        while (lo < hi) { int mid = (lo + hi) / 2; if (m->entries[mid].addr < a) lo = mid + 1; else hi = mid; }
        if (lo == m->count || m->entries[lo].addr != a) { printf("SEED %s %x\n", m->name, a); die("code not found by the analyzer", a); }
        cache[h].a = a; cache[h].fn = m->entries[lo].fn;
        return cache[h].fn;
    }
    die("jump to an address with no loaded code", a);
    return 0;
}

#define IRQ_RETURN 0xFFFF0100u
static int depth;
void call_indirect(CPU *c, u32 a) {
    c->pc = a;
    if (depth > 400 || a == IRQ_RETURN) return;     /* unwind to the main loop, which carries on from pc */
    depth++; find(a)(c, a); depth--;
}
static void enter_irq(CPU *c) {
    u32 psr = get_cpsr(c), ret = (c->pc & ~1u) + 4, pc = c->pc;
    set_cpsr(c, 0x92, 0xFF);
    c->spsr = psr; c->r[14] = ret; c->pc = pc;
    u32 sp = c->r[13] -= 24;
    for (int i = 0; i < 4; i++) wr32(sp + 4 * i, c->r[i]);
    wr32(sp + 16, c->r[12]); wr32(sp + 20, c->r[14]);
    c->r[14] = IRQ_RETURN;
    c->pc = rd32a(DTCM_BASE + 0x3FFC);
}
static void leave_irq(CPU *c) {
    u32 sp = c->r[13];
    for (int i = 0; i < 4; i++) c->r[i] = rd32a(sp + 4 * i);
    c->r[12] = rd32a(sp + 16); c->r[14] = rd32a(sp + 20); c->r[13] = sp + 24;
    u32 ret = c->r[14] - 4;
    set_cpsr(c, c->spsr, 0xFFFFFFFFu);
    c->pc |= ret;
}

/* What the console does when it starts: program from the cartridge into memory, then its first instruction. */
static int boot(void) {
    u32 off = P32(rom_head + 0x20), ram = P32(rom_head + 0x28), n = P32(rom_head + 0x2C);
    if (off > rom_size || n > rom_size - off || n > 0x300000) { printf("bad ROM header\n"); return 0; }
    for (u32 i = 0; i < n; i += 4) P32(main_ram + ((ram + i) & 0x3FFFFC)) = rom_word(off + i);
    arm7_boot();
    flush_dispatch();
    memset(&cpu, 0, sizeof cpu); cpu.mode = 0xD3; cpu.pc = P32(rom_head + 0x24);
    return 1;
}

int main(int argc, char **argv) {
    setvbuf(stdout, 0, _IONBF, 0);
#ifdef __psp__
    freopen("log.txt", "w", stdout); setvbuf(stdout, 0, _IONBF, 0);
    argv = (char *[]){"nsmb", "nsmb.nds"}; argc = 2;
    static char keys[4096]; FILE *k = fopen("keys.txt", "r");      /* a scripted test run */
    if (k) { fread(keys, 1, sizeof keys - 1, k); fclose(k); input_script = keys; }
#endif
    FILE *s = fopen("skip.txt", "r");           /* tests: do not draw before this frame */
    if (s) { unsigned n; if (fscanf(s, "%u", &n) == 1) draw_from = n; fclose(s); }
    if (argc < 2) { printf("usage: nsmb rom.nds [frames]\n"); return 2; }
    int window = argc < 3;
    u32 limit = window ? 0xFFFFFFFF : (u32)atoi(argv[2]), drawn = 0;
    if (argc > 3) input_script = argv[3];
    if (!rom_open(argv[1])) return 2;
    if (!boot()) return 2;
    if (window && !win_open()) { printf("cannot open a window\n"); return 1; }
    u32 shown = 0;
    while (frame < limit) {
        if (reset_wanted) { reset_wanted = 0; printf("[%u] restart, parameter %08x\n", frame, P32(main_ram + 0x3FFC20)); hw_reset(); sound_reset(); boot(); }
        if (halted) { while (!(IO32(0x210) & IO32(0x214))) { next_scanline(); if (frame >= limit) break; } halted = 0; }
        else if (cpu.budget <= 0 && !spared) next_scanline();
        if (cpu.budget <= 0) cpu.budget = spared ? spared : 400;
        spared = 0;
        if (!(cpu.mode & 0x80) && IO32(0x208) & 1 && IO32(0x210) & IO32(0x214)) enter_irq(&cpu);
        if (cpu.pc == IRQ_RETURN) { leave_irq(&cpu); continue; }
        depth = 0;
        find(cpu.pc)(&cpu, cpu.pc);
        if (window && frame != drawn) { drawn = frame; if (!win_frame()) return 0; }
        if (!window && frame != drawn && frame >= draw_from) {
            static FILE *f; static u32 bytes;
            if (!f) { f = fopen("build/sound.wav", "wb"); sound_log = 1; }
            if (f) {
                drawn = frame; bytes += (u32)sound_count * 4;
                u32 h[11] = {0x46464952, bytes + 36, 0x45564157, 0x20746D66, 16, 1 | 2 << 16, 32768, 32768 * 4, 4 | 16 << 16, 0x61746164, bytes};
                fseek(f, 0, SEEK_SET); fwrite(h, 4, 11, f); fseek(f, 0, SEEK_END); fwrite(sound_out, 4, (size_t)sound_count, f);
            }
        }
        if (!window && frame >= shown + 60) { shown = frame; printf("[%u] alive pc=%08x DISPCNT=%08x/%08x IE=%08x\n", frame, cpu.pc, IO32(0), IO32(0x1000), IO32(0x210)); }
    }
    dump_view(); write_bmp("build/screen.bmp");
    printf("END frame %u pc=%08x lr=%08x\n", frame, cpu.pc, cpu.r[14]);
    return 0;
}
