/* Stand-in for the SDK's ARM7 sound driver: sequence player, instruments and a 16-channel mixer.
   shortcut: ARM9 surround/headphone processing (capture on channels 1 and 3) is bypassed: plain stereo. */
#include <math.h>
#include <string.h>
#include "nds.h"

#define RATE SOUND_RATE
s16 sound_out[600][2]; int sound_count, sound_log;     /* what the last frame produced */

static u8 *at(u32 a) { return main_ram + (a & 0x3FFFFF); }
static u32 r32(u32 a) { return P32(at(a & ~3u)); }
static u32 r16(u32 a) { return P16(at(a & ~1u)); }
static u32 shared, locked, master = 127;

/* The game writes some of these fields by offset, so the first part follows the SDK's layout. */
typedef struct { u8 target, speed, depth, range; u16 delay; } Lfo;
typedef struct {
    u8 flags, pan_range; u16 program; u8 volume, expression; s8 bend; u8 bend_range; s8 pan, ext_pan; s16 ext_fader, ext_pitch;
    u8 attack, decay, sustain, release, prio; s8 transpose; u8 porta_key, porta_time; s16 sweep; Lfo mod; u16 channels;
    s32 wait; u32 base, cur; u32 stack[3]; u8 loops[3], depth;
    u8 open, note_wait, mute, tie, finish_wait, porta, cmp, limited;
} Track;
typedef struct {
    u8 state, no, pad[2], prio, volume; s16 ext_fader; u8 pad2[16]; u16 tempo, ratio, counter, pad3; u32 bank;
    u8 active, started, paused; Track t[16];
} Player;
static Player players[16];

enum { ATTACK, DECAY, SUSTAIN, RELEASE };
typedef struct {
    u8 on, kind, format, loop, duty, status, prio, key, root, attack, decay_p, sustain, release_p;  /* kind: 1 wave, 2 square, 3 noise */
    s8 player, track; s32 length, atten, vel, user_vol, fade; s32 user_pitch, init_pan, user_pan, pan_range;
    s16 sweep; s32 sweep_len, sweep_pos; u8 auto_sweep; Lfo lfo; u32 lfo_wait, lfo_pos;
    u32 wave, data, loop_start, end, timer; u64 pos, step;          /* 32.32 */
    u32 done; s32 pred, index, loop_pred, loop_index, sample; u32 noise;
    float left, right; s32 last_vol;
} Chan;
static Chan ch[16];

/* ---- conversions ---- */
static s32 square_db(u32 x) {                /* tenths of a dB */
    static s16 t[128];
    if (!t[0]) for (int i = t[0] = -32768, v = 1; v < 128; v++) { i = (int)lround(400 * log10(v / 127.0)); t[v] = (s16)(i < -722 ? -722 : i); }
    return t[x & 127];
}
static u32 attack_rate(u32 v) {
    static const u8 t[19] = {0x00, 0x01, 0x05, 0x0E, 0x1A, 0x26, 0x33, 0x3F, 0x49, 0x54, 0x5C, 0x64, 0x6D, 0x74, 0x7B, 0x7F, 0x84, 0x89, 0x8F};
    return v < 109 ? 255 - v : t[127 - (v & 127)];
}
static u32 fall_rate(u32 v) { return v >= 127 ? 0xFFFF : v == 126 ? 0x3C00 : v < 50 ? v * 2 + 1 : 0x1E00 / (126 - v); }
static u32 random16(void) { static u32 u = 0x12345678; u = u * 1664525 + 1013904223; return u >> 16; }

/* ---- channels ---- */
static void release_channel(Chan *c) { c->prio = 1; c->status = RELEASE; }
static void track_release(int p, int t, int rate, int detach) {
    for (int i = 0; i < 16; i++) if (ch[i].on && ch[i].player == p && ch[i].track == t) {
        if (rate >= 0) ch[i].release_p = (u8)rate;
        release_channel(&ch[i]);
        if (detach) ch[i].player = -1;
    }
}
static Chan *allocate(u32 mask, int prio) {
    static const u8 order[16] = {4, 5, 6, 7, 2, 0, 3, 1, 8, 9, 10, 11, 14, 12, 15, 13};
    Chan *best = 0;
    for (int i = 0; i < 16; i++) {
        Chan *c = &ch[order[i]]; int cp = c->on ? c->prio : 0, bp = best ? best->on ? best->prio : 0 : 0;
        if (!((mask & ~locked) >> order[i] & 1)) continue;
        if (!best || cp < bp || (cp == bp && (c->on ? c->last_vol : -9999) < (best->on ? best->last_vol : -9999))) best = c;
    }
    return best && (!best->on || best->prio <= prio) ? best : 0;
}
static u32 wave_address(u32 bank, u32 param) {
    u32 arc = r32(bank + 0x18 + (r16(param + 2) & 3) * 8), n = r16(param);
    if (arc < 0x02000000 || n >= r32(arc + 0x38)) return 0;
    u32 o = r32(arc + 0x3C + n * 4);
    return !o ? 0 : o < 0x02000000 ? arc + o : o;
}
/* Find the instrument for a key: returns its type and where its parameters are. */
static u32 instrument(u32 bank, u32 program, u32 key, u32 *param) {
    if (bank < 0x02000000 || program >= r32(bank + 0x38)) return 0;
    u32 v = r32(bank + 0x3C + program * 4), type = v & 0xFF, a = bank + (v >> 8);
    if (type >= 1 && type <= 5) { *param = a; return type; }
    if (type == 16) {
        u32 lo = *at(a), hi = *at(a + 1);
        if (key < lo || key > hi) return 0;
        a += 2 + (key - lo) * 12;
    } else if (type == 17) {
        u32 i = 0;
        while (i < 8 && key > *at(a + i)) i++;
        if (i == 8) return 0;
        a += 8 + i * 12;
    } else return 0;
    *param = a + 2;
    return r16(a) & 0xFF;
}
static void play_note(Player *p, int tn, u32 key, u32 vel, s32 length) {
    Track *t = &p->t[tn]; Chan *c = 0; int pn = (int)(p - players);
    if (t->tie) for (int i = 0; i < 16; i++) if (ch[i].on && ch[i].player == pn && ch[i].track == tn) c = &ch[i];
    if (c) { c->key = (u8)key; c->vel = square_db(vel); }
    else {
        u32 q, type = instrument(p->bank, t->program, key, &q);
        if (type < 1 || type > 4) return;
        u32 mask = type == 2 ? 0x3F00 : type == 3 ? 0xC000 : 0xFFFF, prio = p->prio + t->prio, wave = 0;
        if (t->limited) mask &= t->channels;
        if (type == 1) wave = wave_address(p->bank, q); else if (type == 4) wave = r32(q);
        if ((type == 1 || type == 4) && wave < 0x02000000) return;
        c = allocate(mask, prio > 255 ? 255 : (int)prio);
        if (!c) return;
        memset(c, 0, sizeof *c);
        c->on = 1; c->prio = (u8)(prio > 255 ? 255 : prio); c->player = (s8)pn; c->track = (s8)tn; c->key = (u8)key; c->vel = square_db(vel);
        c->root = *at(q + 4); c->attack = *at(q + 5); c->decay_p = *at(q + 6); c->sustain = *at(q + 7); c->release_p = *at(q + 8); c->init_pan = *at(q + 9) - 64;
        c->length = t->tie ? -1 : length;
        if (c->release_p == 0xFF) { c->length = -1; c->release_p = 0; }
        c->atten = -92544; c->pan_range = 127;
        if (type == 2 || type == 3) { c->kind = (u8)type; c->duty = r16(q) & 7; c->timer = 8006; c->noise = 0x7FFF; }
        else {
            c->kind = 1; c->wave = wave; c->format = *at(wave); c->loop = *at(wave + 1); c->timer = r16(wave + 4); c->data = wave + 12;
            u32 ls = r16(wave + 6), all = ls + r32(wave + 8);
            if (c->format == 2) { c->data += 4; c->pred = c->loop_pred = (s16)r16(wave + 12); c->index = c->loop_index = *at(wave + 14) & 127; if (c->index > 88) c->index = 88; c->loop_start = ls ? (ls - 1) * 8 : 0; c->end = all ? (all - 1) * 8 : 0; }
            else { c->loop_start = ls * (c->format ? 2 : 4); c->end = all * (c->format ? 2 : 4); }
            if (!c->end || !c->timer) { c->on = 0; return; }
        }
    }
    if (t->attack != 0xFF) c->attack = t->attack;
    if (t->decay != 0xFF) c->decay_p = t->decay;
    if (t->sustain != 0xFF) c->sustain = t->sustain;
    if (t->release != 0xFF) c->release_p = t->release;
    s32 sweep = t->sweep;
    if (t->porta) sweep += ((s32)t->porta_key - (s32)key) * 64;
    c->sweep = (s16)sweep; c->sweep_pos = 0;
    if (!t->porta_time) { c->sweep_len = length; c->auto_sweep = 0; }
    else { c->sweep_len = (t->porta_time * t->porta_time * (sweep < 0 ? -sweep : sweep)) >> 11; c->auto_sweep = 1; }
}

/* ---- sequences ---- */
static s16 *variable(int p, u32 n) {
    static s16 none; none = 0;
    if (!shared || n >= 32) return &none;
    return (s16 *)at(shared + (n < 16 ? 0x20 + p * 0x24 + n * 2 : 0x260 + (n - 16) * 2));
}
static u32 byte(Track *t) { return *at(t->cur++); }
static u32 offset(Track *t) { u32 v = byte(t); v |= byte(t) << 8; return v | byte(t) << 16; }
enum { BYTE, SHORT, VLV, RANDOM, VARIABLE };
static s32 argument(Player *p, Track *t, int type) {
    if (type == BYTE) return (s32)byte(t);
    if (type == VLV) { u32 v = 0, b; int n = 0; do { b = byte(t); v = v << 7 | (b & 127); } while (b & 128 && ++n < 5); return (s32)v; }
    if (type == VARIABLE) return *variable((int)(p - players), byte(t));
    s32 lo = (s16)(byte(t) | byte(t) << 8);
    if (type == SHORT) return lo;
    s32 hi = (s16)(byte(t) | byte(t) << 8);
    return lo + (s32)((s64)random16() * (hi - lo + 1) >> 16);
}
static void open_track(Track *t, u32 base, u32 off) { t->open = 1; t->base = base; t->cur = base + off; }
static void reset_track(Track *t) {
    memset(t, 0, sizeof *t);
    t->note_wait = t->cmp = 1; t->pan_range = t->volume = t->expression = 127; t->attack = t->decay = t->sustain = t->release = 0xFF;
    t->prio = 64; t->bend_range = 2; t->porta_key = 60; t->mod.speed = 16; t->mod.range = 1; t->channels = 0xFFFF;
}
static void mute(int p, int tn, int m) {
    Track *t = &players[p].t[tn];
    t->mute = m != 0;
    if (m >= 2) track_release(p, tn, m == 3 ? 127 : -1, m == 3);
}
/* One tick of one track. Returns 1 when the track has ended. */
static int step_track(Player *p, int tn) {
    Track *t = &p->t[tn]; int pn = (int)(p - players), mine = 0;
    for (int i = 0; i < 16; i++) {
        Chan *c = &ch[i];
        if (!c->on || c->player != pn || c->track != tn) continue;
        mine = 1;
        if (c->length > 0) c->length--;
        if (!c->auto_sweep && c->sweep_pos < c->sweep_len) c->sweep_pos++;
    }
    if (t->finish_wait) { if (mine) return 0; t->finish_wait = 0; }
    if (t->wait > 0 && --t->wait > 0) return 0;
    for (int guard = 0; !t->wait && !t->finish_wait; guard++) {
        if (guard > 5000) { printf("[%u] sequence runs without waiting\n", frame); return 1; }
        int run = 1, over = -1; u32 cmd = byte(t);
        if (cmd == 0xA2) { run = t->cmp; cmd = byte(t); }
        if (cmd == 0xA0) { over = RANDOM; cmd = byte(t); } else if (cmd == 0xA1) { over = VARIABLE; cmd = byte(t); }
        #define ARG(type) argument(p, t, over >= 0 ? over : type)
        if (cmd < 0x80) {
            u32 vel = byte(t); s32 len = ARG(VLV), key = (s32)cmd + t->transpose;
            if (!run) continue;
            key = key < 0 ? 0 : key > 127 ? 127 : key;
            if (!t->mute) play_note(p, tn, (u32)key, vel, len > 0 ? len : -1);
            t->porta_key = (u8)key;
            if (t->note_wait) { t->wait = len; if (!len) t->finish_wait = 1; }
            continue;
        }
        switch (cmd >> 4) {
        case 8: { s32 v = ARG(VLV); if (!run) break; if (cmd == 0x80) t->wait = v; else if (cmd == 0x81) t->program = (u16)v; break; }
        case 9:
            if (cmd == 0x93) { u32 n = byte(t) & 15, o = offset(t); if (run && (int)n != tn) { track_release(pn, (int)n, -1, 1); open_track(&p->t[n], t->base, o); } }
            else { u32 o = offset(t); if (run) { if (cmd == 0x95 && t->depth < 3) t->stack[t->depth++] = t->cur; t->cur = t->base + o; } }
            break;
        case 0xB: {
            u32 n = byte(t); s32 v = ARG(SHORT); if (!run) break;
            s16 *x = variable(pn, n);
            switch (cmd & 15) {
            case 0: *x = (s16)v; break;
            case 1: *x = (s16)(*x + v); break;
            case 2: *x = (s16)(*x - v); break;
            case 3: *x = (s16)(*x * v); break;
            case 4: if (v) *x = (s16)(*x / v); break;
            case 5: *x = (s16)(v >= 0 ? v > 15 ? 0 : *x << v : *x >> (v < -15 ? 15 : -v)); break;
            case 6: { s32 m = v < 0 ? -v : v, r = (s32)((s64)random16() * (m + 1) >> 16); *x = (s16)(v < 0 ? -r : r); break; }
            case 8: t->cmp = *x == v; break;
            case 9: t->cmp = *x >= v; break;
            case 10: t->cmp = *x > v; break;
            case 11: t->cmp = *x <= v; break;
            case 12: t->cmp = *x < v; break;
            case 13: t->cmp = *x != v; break;
            }
            break;
        }
        case 0xC: case 0xD: {
            u32 v = (u32)ARG(BYTE) & 0xFF; if (!run) break;
            switch (cmd) {
            case 0xC0: t->pan = (s8)(v - 64); break;
            case 0xC1: t->volume = (u8)v; break;
            case 0xC2: p->volume = (u8)v; break;
            case 0xC3: t->transpose = (s8)v; break;
            case 0xC4: t->bend = (s8)v; break;
            case 0xC5: t->bend_range = (u8)v; break;
            case 0xC6: t->prio = (u8)v; break;
            case 0xC7: t->note_wait = v & 1; break;
            case 0xC8: t->tie = v & 1; track_release(pn, tn, -1, 1); break;
            case 0xC9: t->porta_key = (u8)(v + t->transpose); t->porta = 1; break;
            case 0xCA: t->mod.depth = (u8)v; break;
            case 0xCB: t->mod.speed = (u8)v; break;
            case 0xCC: t->mod.target = (u8)v; break;
            case 0xCD: t->mod.range = (u8)v; break;
            case 0xCE: t->porta = v & 1; break;
            case 0xCF: t->porta_time = (u8)v; break;
            case 0xD0: t->attack = (u8)v; break;
            case 0xD1: t->decay = (u8)v; break;
            case 0xD2: t->sustain = (u8)v; break;
            case 0xD3: t->release = (u8)v; break;
            case 0xD4: if (t->depth < 3) { t->loops[t->depth] = (u8)v; t->stack[t->depth++] = t->cur; } break;
            case 0xD5: t->expression = (u8)v; break;
            case 0xD7: mute(pn, tn, (int)v); break;
            }
            break;
        }
        case 0xE: { s32 v = ARG(SHORT); if (!run) break; if (cmd == 0xE0) t->mod.delay = (u16)v; else if (cmd == 0xE1) p->tempo = (u16)v; else if (cmd == 0xE3) t->sweep = (s16)v; break; }
        case 0xF:
            if (cmd == 0xFE) { byte(t); byte(t); break; }
            if (!run) break;
            if (cmd == 0xFC) { if (t->depth) { u8 *n = &t->loops[t->depth - 1]; if (*n && !--*n) t->depth--; else t->cur = t->stack[t->depth - 1]; } }
            else if (cmd == 0xFD) { if (t->depth) t->cur = t->stack[--t->depth]; }
            else if (cmd == 0xFF) return 1;
            break;
        }
    }
    return 0;
}
static void stop_player(int n) {
    for (int t = 0; t < 16; t++) { track_release(n, t, -1, 1); players[n].t[t].open = 0; }
    players[n].active = players[n].started = 0;
}
static void prepare(u32 n, u32 base, u32 off, u32 bank) {
    Player *p = &players[n & 15];
    if (p->active) stop_player((int)n);
    memset(p, 0, sizeof *p);
    p->active = 1; p->no = (u8)n; p->prio = 64; p->volume = 127; p->tempo = 120; p->ratio = 256; p->counter = 240; p->bank = bank;
    for (int t = 0; t < 16; t++) reset_track(&p->t[t]);
    open_track(&p->t[0], base, off);
    if (shared) { for (u32 v = 0; v < 16; v++) *variable((int)n, v) = -1; P32(at(shared + 0x40 + n * 0x24)) = 0; }
}
static void run_player(int n) {
    Player *p = &players[n]; int ticks = 0;
    while (p->counter >= 240) { p->counter -= 240; ticks++; }
    for (int k = 0; k < ticks; k++) {
        int alive = 0;
        for (int t = 0; t < 16; t++) if (p->t[t].open) { if (step_track(p, t)) { track_release(n, t, -1, 1); p->t[t].open = 0; } else alive = 1; }
        if (!alive) { stop_player(n); return; }
    }
    if (shared) P32(at(shared + 0x40 + n * 0x24)) += (u32)ticks;
    p->counter = (u16)(p->counter + (p->tempo * p->ratio >> 8));
}
static void update_from_track(Chan *c) {
    Player *p = &players[c->player]; Track *t = &p->t[c->track];
    c->fade = t->ext_fader + p->ext_fader;
    if (c->status == RELEASE) return;
    s32 pan = t->pan;
    if (t->pan_range != 127) pan = (pan * t->pan_range + 64) >> 7;
    pan += t->ext_pan;
    c->user_vol = square_db(t->volume) + square_db(t->expression) + square_db(p->volume);
    c->user_pitch = (t->bend * (t->bend_range << 6) >> 7) + t->ext_pitch;
    c->user_pan = pan < -128 ? -128 : pan > 127 ? 127 : pan; c->pan_range = t->pan_range; c->lfo = t->mod;
    if (!c->length) release_channel(c);
}
static void update_channel(Chan *c) {
    s32 vol = c->vel + c->user_vol + c->fade, pitch = ((s32)c->key - c->root) * 64 + c->user_pitch, pan = 0, low = square_db(c->sustain) * 128;
    if (c->status == ATTACK) { c->atten = -(s32)((s64)-c->atten * attack_rate(c->attack) >> 8); if (!c->atten) c->status = DECAY; }
    else if (c->status == DECAY) { c->atten -= (s32)fall_rate(c->decay_p); if (c->atten <= low) { c->atten = low; c->status = SUSTAIN; } }
    else if (c->status == RELEASE) c->atten -= (s32)fall_rate(c->release_p);
    vol += c->atten >> 7;
    if (c->sweep && c->sweep_pos < c->sweep_len) { pitch += (s32)((s64)c->sweep * (c->sweep_len - c->sweep_pos) / c->sweep_len); if (c->auto_sweep) c->sweep_pos++; }
    if (c->lfo_wait < c->lfo.delay) c->lfo_wait++;
    else if (c->lfo.depth) {
        s32 v = (s32)lroundf(127 * sinf((c->lfo_pos >> 8) * (6.2831853f / 128))) * c->lfo.depth * c->lfo.range;
        if (c->lfo.target == 0) pitch += v * 64 >> 14; else if (c->lfo.target == 1) vol += v * 60 >> 14; else pan += v * 64 >> 14;
        c->lfo_pos = (c->lfo_pos + (c->lfo.speed << 6)) & 0x7FFF;
    }
    pan += c->init_pan;
    if (c->pan_range != 127) pan = (pan * c->pan_range + 64) >> 7;
    pan += c->user_pan + 64;
    pan = pan < 0 ? 0 : pan > 126 ? 128 : pan;
    c->last_vol = vol;
    if (c->status == RELEASE && vol <= -723) { c->on = 0; return; }
    float g = vol <= -723 ? 0 : vol >= 0 ? 1 : powf(10, vol / 200.0f);
    c->left = g * (128 - pan) / 128; c->right = g * pan / 128;
    float tm = c->timer * powf(2, -pitch / 768.0f);
    c->step = (u64)(16756991.0f / RATE / (tm < 16 ? 16 : tm > 65535 ? 65535 : tm) * 16777216.0f) << 8;
}
static void driver_tick(void) {
    for (int n = 0; n < 16; n++) if (players[n].active && players[n].started && !players[n].paused) run_player(n);
    for (int i = 0; i < 16; i++) if (ch[i].on) { if (ch[i].player >= 0) update_from_track(&ch[i]); update_channel(&ch[i]); }
}

/* ---- mixer ---- */
static void next_adpcm(Chan *c, u32 i) {
    static const s8 move[8] = {-1, -1, -1, -1, 2, 4, 6, 8};
    static u16 steps[89];
    if (!steps[0]) { static const u16 t[89] = {7,8,9,10,11,12,13,14,16,17,19,21,23,25,28,31,34,37,41,45,50,55,60,66,73,80,88,97,107,118,130,143,157,173,190,209,230,253,279,307,337,371,408,449,494,544,598,658,724,796,876,963,1060,1166,1282,1411,1552,1707,1878,2066,2272,2499,2749,3024,3327,3660,4026,4428,4871,5358,5894,6484,7132,7845,8630,9493,10442,11487,12635,13899,15289,16818,18500,20350,22385,24623,27086,29794,32767}; memcpy(steps, t, sizeof t); }
    u32 n = *at(c->data + i / 2) >> 4 * (i & 1) & 15; s32 s = steps[c->index], d = s >> 3;
    if (n & 1) d += s >> 2;
    if (n & 2) d += s >> 1;
    if (n & 4) d += s;
    c->pred += n & 8 ? -d : d;
    if (c->pred > 32767) c->pred = 32767;
    if (c->pred < -32767) c->pred = -32767;
    c->index += move[n & 7];
    if (c->index < 0) c->index = 0;
    if (c->index > 88) c->index = 88;
}
static s32 next_sample(Chan *c) {
    if (c->kind == 2) { u32 i = (u32)(c->pos >> 32) & 7; c->pos += c->step; return c->duty == 7 || i < 7u - c->duty ? -32767 : 32767; }
    if (c->kind == 3) {
        for (c->pos += c->step; c->pos >> 32; c->pos -= 1ull << 32) { u32 carry = c->noise & 1; c->noise >>= 1; if (carry) c->noise ^= 0x6000; c->sample = carry ? -32767 : 32767; }
        return c->sample;
    }
    u32 i = (u32)(c->pos >> 32);
    while (i >= c->end) {
        if (!c->loop || c->end <= c->loop_start) { c->on = 0; return 0; }
        c->pos -= (u64)(c->end - c->loop_start) << 32; i = (u32)(c->pos >> 32);
        if (c->format == 2) { while (c->done < c->end) next_adpcm(c, c->done++); c->done = c->loop_start; c->pred = c->loop_pred; c->index = c->loop_index; }
    }
    s32 v;
    if (c->format == 0) v = (s8)*at(c->data + i) * 256;
    else if (c->format == 1) v = (s16)r16(c->data + i * 2);
    else {
        while (c->done <= i) { if (c->done == c->loop_start) { c->loop_pred = c->pred; c->loop_index = c->index; } next_adpcm(c, c->done++); }
        v = c->pred;
    }
    c->pos += c->step;
    return v;
}
static void publish(void) {
    if (!shared) return;
    u32 m = 0;
    for (int n = 0; n < 16; n++) m |= (u32)players[n].active << n;
    P32(at(shared + 4)) = m;
}
/* One video frame of sound; the driver runs every 2728 * 64 bus cycles. */
void sound_reset(void) { memset(players, 0, sizeof players); memset(ch, 0, sizeof ch); shared = locked = 0; master = 127; }
void sound_frame(void) {
    static float owed; static s32 until;     /* 16.16 samples to the next driver run */
    owed += RATE / 59.8261f;
    sound_count = (int)owed; owed -= sound_count;
    for (int k = 0; k < sound_count; k++) {
        if ((until -= 65536) <= 0) { until += (s32)(2728 * 64 / 33513982.0 * RATE * 65536); driver_tick(); }
        float l = 0, r = 0;
        for (int i = 0; i < 16; i++) if (ch[i].on) { s32 s = next_sample(&ch[i]); l += s * ch[i].left; r += s * ch[i].right; }
        l *= master / 127.0f; r *= master / 127.0f;
        sound_out[k][0] = (s16)(l > 32767 ? 32767 : l < -32768 ? -32768 : l); sound_out[k][1] = (s16)(r > 32767 ? 32767 : r < -32768 ? -32768 : r);
    }
    publish();
}

/* ---- commands from the game ---- */
static void set_field(void *base, u32 limit, u32 off, u32 value, u32 size) {
    if (off + size > limit || (size != 1 && size != 2 && size != 4)) { printf("sound field %x size %u not handled\n", off, size); return; }
    memcpy((u8 *)base + off, &value, size);
}
static void command(u32 id, const u32 *a) {
    u32 n = a[0] & 15; Player *p = &players[n];
    switch (id) {
    case 0: prepare(n, a[1], a[2], a[3]); p->started = 1; break;
    case 1: if (p->active) stop_player((int)n); break;
    case 2: prepare(n, a[1], a[2], a[3]); break;
    case 3: p->started = 1; break;
    case 4: p->paused = a[1] & 1; if (p->paused) for (int t = 0; t < 16; t++) track_release((int)n, t, 127, 1); break;
    case 5: for (u32 k = 0; k < a[1] && p->active; k++) for (int t = 0; t < 16; t++) if (p->t[t].open) { p->t[t].mute |= 2; if (step_track(p, t)) p->t[t].open = 0; p->t[t].mute &= 1; } break;
    case 6: set_field(p, 0x20, a[1], a[2], a[3]); break;
    case 7: for (int t = 0; t < 16; t++) if (a[1] >> t & 1) set_field(&p->t[t], 0x20, a[2], a[3], a[0] >> 24); break;
    case 8: for (int t = 0; t < 16; t++) if (a[1] >> t & 1) mute((int)n, t, (int)a[2]); break;
    case 9: for (int t = 0; t < 16; t++) if (a[1] >> t & 1) { p->t[t].channels = (u16)a[2]; p->t[t].limited = 1; } break;
    case 10: *variable((int)n, a[1] & 15) = (s16)a[2]; break;
    case 11: *variable(0, 16 + (a[0] & 15)) = (s16)a[1]; break;
    case 14: case 15: case 16: if ((a[0] & 15) != 1 && (a[0] & 15) != 3) printf("[%u] direct sound channel %u not handled\n", frame, a[0] & 15); break;
    case 23: master = a[0] & 127; break;
    case 26: locked |= a[0]; for (int i = 0; i < 16; i++) if (a[0] >> i & 1) ch[i].on = 0; break;
    case 27: locked &= ~a[0]; break;
    case 28: for (int i = 0; i < 16; i++) if (a[0] >> i & 1 && !(locked >> i & 1)) ch[i].on = 0; break;
    case 29: shared = a[0]; break;
    case 30: for (int i = 0; i < 16; i++) if (players[i].active) for (int t = 0; t < 16; t++) if (players[i].t[t].open && players[i].t[t].cur >= a[0] && players[i].t[t].cur <= a[1]) { stop_player(i); break; } break;
    case 31: for (int i = 0; i < 16; i++) if (players[i].active && players[i].bank >= a[0] && players[i].bank <= a[1]) stop_player(i); break;
    case 32: for (int i = 0; i < 16; i++) if (ch[i].on && ch[i].kind == 1 && ch[i].wave >= a[0] && ch[i].wave <= a[1]) ch[i].on = 0; break;
    }
}
/* A linked list of commands; the game waits until the shared counter says it is finished. */
void sound_commands(u32 list) {
    if (list < 0x02000000) return;
    int guard = 0;
    for (u32 p = list; p && guard < 1024; p = r32(p), guard++) {
        u32 a[4] = {r32(p + 8), r32(p + 12), r32(p + 16), r32(p + 20)}, id = r32(p + 4);
        if (sound_log) printf("[%u] sound %u: %x %x %x %x\n", frame, id, a[0], a[1], a[2], a[3]);
        command(id, a);
    }
    if (shared) P32(at(shared))++;
    publish();
}
