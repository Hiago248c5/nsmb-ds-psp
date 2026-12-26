"""Compare translated instructions with Unicorn (ARM946) on random states."""
import collections, ctypes, os, random, struct, subprocess, sys
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "tools"))
import armc
from unicorn import Uc, UcError, UC_ARCH_ARM, UC_MODE_ARM
from unicorn.arm_const import *

SEED = int(sys.argv[1]) if len(sys.argv) > 1 else 1
random.seed(SEED)
STATES = 6
CODE, RAM = 0x02300000, 0x02000000
AL = 0xE0000000
R = random.getrandbits


def lo():
    return random.randrange(13)


def distinct(n):
    return random.sample(range(13), n)


def gen_arm():
    k = random.choice(["dp"] * 6 + ["ls"] * 3 + ["misc"] * 3 + ["ldm"] * 2 + ["mul", "mull", "dsp", "sat", "clz", "swp", "msr", "mrs", "bx", "b", "bl", "blx"])
    cc = R(4) % 15 << 28 if R(1) else AL
    if k == "dp":
        op, s, rn, rd = R(4), R(1), R(4), R(4)
        if 8 <= op <= 11:
            s, rd = 1, 0
        if rd == 15:
            s = 0
        if op in (13, 15):
            rn = 0
        f = R(2)
        o = 1 << 25 | R(12) if f == 0 else R(8) << 4 & 0xFE0 | R(5) << 7 | R(4) if f < 3 else lo() << 8 | R(2) << 5 | 16 | lo()
        if f == 3:
            rn, rd = rn % 13, rd % 13
        return k, cc | op << 21 | s << 20 | rn << 16 | rd << 12 | o
    if k == "ls":
        n, d, m = distinct(3)
        w = cc | 1 << 26 | R(3) << 22 | R(2) << 20 | n << 16 | d << 12
        if not w >> 24 & 1:
            w &= ~(1 << 21)
        return k, w | (1 << 25 | R(5) << 7 | R(2) << 5 | m if R(1) else R(12) & ~3)
    if k == "misc":
        n, d, m = distinct(3)
        load, sh = random.choice([(0, 1), (1, 1), (1, 2), (1, 3), (0, 2), (0, 3)])
        if not load and sh > 1:
            d &= ~1
            if n in (d, d + 1) or m in (d, d + 1):
                return gen_arm()
        w = cc | R(2) << 23 | R(1) << 21 | load << 20 | n << 16 | d << 12 | 0x90 | sh << 5
        if not w >> 24 & 1:
            w &= ~(1 << 21)
        return k, w | (1 << 22 | (R(4) << 8 | R(4)) & ~7 if R(1) else m)
    if k == "ldm":
        n, lst = lo(), R(15) & R(15) & ~(1 << 13) or 1
        load = R(1)
        if load and not R(2):
            lst |= 1 << 15
        w = cc | 4 << 25 | R(2) << 23 | R(1) << 21 | load << 20 | n << 16 | lst
        if w >> 21 & 1 and lst >> n & 1:
            w &= ~(1 << 21)
        return k, w
    if k == "mul":
        d, n, s, m = distinct(4)
        op = R(2)   # MUL needs zero in the Rn field
        return k, cc | op << 20 | d << 16 | (n if op & 2 else 0) << 12 | s << 8 | 0x90 | m
    if k == "mull":
        d, n, s, m = distinct(4)
        return k, cc | 1 << 23 | R(3) << 20 | d << 16 | n << 12 | s << 8 | 0x90 | m
    if k == "dsp":
        d, n, s, m = distinct(4)
        op = R(2)
        xy = R(2)
        n = 0 if op == 3 or op == 1 and xy & 1 else n
        return k, cc | 1 << 24 | op << 21 | d << 16 | n << 12 | s << 8 | 0x80 | xy << 5 | m
    if k == "sat":
        d, n, m = distinct(3)
        return k, cc | 1 << 24 | R(2) << 21 | n << 16 | d << 12 | 0x50 | m
    if k == "clz":
        return k, cc | 0x016F0F10 | lo() << 12 | lo()
    if k == "swp":
        n, d, m = distinct(3)
        return k, cc | 0x01000090 | R(1) << 22 | n << 16 | d << 12 | m
    if k == "msr":
        return k, cc | 0x0128F000 | lo()
    if k == "mrs":
        return k, cc | 0x010F0000 | lo() << 12
    if k == "bx":
        return k, cc | (0x012FFF30 if R(1) else 0x012FFF10) | lo()
    off = R(12) - 2048 & 0xFFFFFF
    return k, {"b": cc | 0x0A000000, "bl": cc | 0x0B000000, "blx": 0xFA000000 | R(1) << 24}[k] | off


def gen_thumb():
    h = R(16)
    if h >> 11 in (0x1D, 0x1E, 0x1F):
        return "t.bl", 0xF000 | (R(3) - 4 & 0x7FF), (0xF800 if R(1) else 0xE800) | R(11) & ~1
    if h >> 8 in (0xDE, 0xDF) or h >> 12 == 0xB and h >> 8 != 0xB0 and h >> 9 not in (0x5A, 0x5E):
        return gen_thumb()
    if h >> 12 == 0xB and h >> 8 != 0xB0 and not h & 0x1FF or h >> 12 == 12 and (not h & 0xFF or h >> (h >> 8 & 7) & 1):
        return gen_thumb()
    if h >> 10 == 0x11:   # high registers: skip unpredictable forms
        d, m = h >> 4 & 8 | h & 7, h >> 3 & 15
        if h >> 8 & 3 == 3:
            h &= ~7
            if h >> 7 & 1 and m == 15 or m == 15:
                return gen_thumb()
        elif d < 8 and m < 8 or h >> 8 & 3 == 1 and d == 15 or 13 in (d, m):
            return gen_thumb()
    return f"t.{h >> 12:x}", h, 0


def wrap(name, ins, nxt):
    """One-instruction function: c->pc is where execution goes next."""
    if ins.kind == "leave":
        b = ins.body
    elif ins.kind in ("jump", "call"):
        link = f"c->r[14] = {nxt:#x}u; " if ins.link else ""
        b = f"{link}c->pc = {ins.target:#x}u;"
    else:
        b = ins.body
    return f"DLL void {name}(CPU *c) {{ c->pc = {nxt:#x}u; if ({ins.cond}) {{ {b} }} }}"


cases, src = [], ['#include "cpu.h"', "#define DLL __declspec(dllexport)"]
rejected = collections.Counter()
while len(cases) < 2500:
    if len(cases) < 1700:
        kind, w = gen_arm()
        at = CODE + 16 * len(cases)
        ins, code, t, size = armc.arm(w, at), struct.pack("<I", w), 0, 4
    else:
        kind, h, h2 = gen_thumb()
        at = CODE + 16 * len(cases)
        ins, size = armc.thumb(h, at, h2)
        code, t = struct.pack("<HH", h, h2), 1
    if ins is None:
        rejected[kind] += 1
        continue
    src.append(wrap(f"f{len(cases)}", ins, at + size | t))
    cases.append((kind, code, t))
src.append("""
DLL u8 main_ram[0x400000]; u8 dtcm[0x4000]; static u32 psr = 0x1F;
u32 slow_read(u32 a, int s) { return 0; } void slow_write(u32 a, u32 v, int s) {}
u32 get_cpsr(CPU *c) { return c->n << 31 | c->z << 30 | c->c << 29 | c->v << 28 | c->q << 27 | psr; }
void set_cpsr(CPU *c, u32 v, u32 m) { if (m >> 24) { c->n = v >> 31; c->z = v >> 30 & 1; c->c = v >> 29 & 1; c->v = v >> 28 & 1; c->q = v >> 27 & 1; } }
void set_spsr(CPU *c, u32 v, u32 m) {} void swi(CPU *c, u32 n) {} u32 cp15_read(CPU *c, u32 o) { return 0; }
void cp15_write(CPU *c, u32 o, u32 v) {} u32 *user_reg(CPU *c, int n) { return &c->r[n]; }""")
os.chdir(os.path.join(ROOT, "build"))
with open(f"t{SEED}.c", "w") as f:
    f.write("\n".join(src))
subprocess.run([os.path.join(ROOT, "toolchain", "w64devkit", "bin", "gcc.exe"), "-O1", "-shared", "-w",
                "-I../runtime", f"t{SEED}.c", "-o", f"t{SEED}.dll"], check=True)
lib = ctypes.CDLL(os.path.abspath(f"t{SEED}.dll"))


class CPU(ctypes.Structure):
    _fields_ = [("r", ctypes.c_uint32 * 16)] + [(n, ctypes.c_uint32) for n in ("n", "z", "c", "v", "q", "pc", "mode", "spsr")] + [("pad", ctypes.c_uint32 * 64)]


ram = (ctypes.c_uint8 * 0x400000).in_dll(lib, "main_ram")
def new_uc():
    u = Uc(UC_ARCH_ARM, UC_MODE_ARM)
    u.ctl_set_cpu_model(UC_CPU_ARM_946)
    u.mem_map(RAM, 0x400000)
    return u


WIN, WLEN = 0x100000, 0x80000
# half the words are valid code addresses, so loads into pc can be checked
pattern = struct.pack(f"<{WLEN // 4}I", *(R(32) if R(1) else RAM + WIN + random.choice([0, 1, 3]) + (R(16) & ~3) for _ in range(WLEN // 4)))
uc = new_uc()
uc.mem_write(RAM + WIN, pattern)
ctypes.memmove(ctypes.addressof(ram) + WIN, pattern, WLEN)
REGS = [UC_ARM_REG_R0 + i for i in range(13)] + [UC_ARM_REG_SP, UC_ARM_REG_LR]
bad, ran, skipped, taken = collections.defaultdict(list), collections.Counter(), collections.Counter(), collections.Counter()


errors = collections.Counter()


def oracle(u, at, code, t, fl, vals, memory):
    """Run one instruction; returns registers, flags, next pc and memory, or None on a fault."""
    u.mem_write(at, code)
    u.reg_write(UC_ARM_REG_CPSR, fl << 27 | 0x1F | t << 5)
    for reg, v in zip(REGS, vals):
        u.reg_write(reg, v)
    try:
        u.emu_start(at | t, 0xFFFFFFFC, count=1)
    except UcError as e:
        errors[str(e)] += 1
        return None
    psr = u.reg_read(UC_ARM_REG_CPSR)
    out = [u.reg_read(x) for x in REGS] + [psr >> 27, u.reg_read(UC_ARM_REG_PC) & ~1 | psr >> 5 & 1]
    if memory:
        m = bytes(u.mem_read(RAM + WIN, WLEN))
        if m != pattern:
            u.mem_write(RAM + WIN, pattern)
        out.append(m)
    return out


retried = 0
faults = collections.defaultdict(set)
for i, (kind, code, t) in enumerate(cases):
    at = CODE + 16 * i
    fn = getattr(lib, f"f{i}")
    w = int.from_bytes(code, "little")
    to_pc = kind == "bx" or kind == "dp" and w >> 12 & 15 == 15 or kind == "t.4"
    memory = kind in ("ls", "misc", "ldm", "swp") or kind[:2] == "t." and kind[2] in "56789bc"
    for _ in range(STATES):
        vals = [random.choice([R(32), R(32), R(8), 0, 0xFFFFFFFF, 0x80000000, 0x7FFFFFFF]) for _ in range(15)]
        if to_pc and (kind != 'dp' or R(1)):
            vals = [RAM + WIN + R(12) if R(2) else v for v in vals]
        if to_pc:   # bits 1:0 == 2 is unpredictable for BX
            vals = [v & ~2 if v & 3 == 2 else v for v in vals]
        if memory:
            vals = [RAM + WIN + 0x40000 + (R(12) & ~7) for _ in range(15)]
            if kind in ("ls", "misc") and not code[3] >> 1 & 1 or kind == "misc":
                vals[code[0] & 15 if code[0] & 15 < 15 else 0] = R(8) & ~7
                vals[code[2] & 15] = RAM + WIN + 0x40000 + (R(12) & ~7)
            if kind == "ls":
                m = code[0] & 15
                if code[3] >> 1 & 1:
                    vals[m] = R(8) & ~7
                    sh, n = code[0] >> 5 & 3, (code[0] >> 7 | code[1] << 1) & 31
                    if sh or n > 6:   # keep the scaled offset small and word aligned
                        vals[m] = random.choice([0, 0x1000 << n & 0xFFFFFFFF if sh == 1 and n < 16 else 0])
            if kind == "t.5":
                vals[(code[0] | code[1] << 8) >> 6 & 7] = R(8) & ~7
                vals[code[0] >> 3 & 7] = RAM + WIN + 0x40000 + (R(12) & ~7)
        fl = R(5)
        c = CPU()
        c.r[:15] = vals
        c.n, c.z, c.c, c.v, c.q = fl >> 4, fl >> 3 & 1, fl >> 2 & 1, fl >> 1 & 1, fl & 1
        fn(ctypes.byref(c))
        got = list(c.r[:15]) + [c.n << 4 | c.z << 3 | c.c << 2 | c.v << 1 | c.q, c.pc]
        if memory:
            m = ctypes.string_at(ctypes.addressof(ram) + WIN, WLEN)
            if m != pattern:
                ctypes.memmove(ctypes.addressof(ram) + WIN, pattern, WLEN)
            got.append(m)
        want = oracle(uc, at, code, t, fl, vals, memory)
        if want != got:   # Unicorn keeps stale state after a fault: decide on a fresh instance
            retried += 1
            uc = new_uc()
            uc.mem_write(RAM + WIN, pattern)
            want = oracle(uc, at, code, t, fl, vals, memory)
            if want is None:
                uc = new_uc()
                uc.mem_write(RAM + WIN, pattern)
                skipped[kind] += 1
                faults[kind].add(code.hex())
                continue
        ran[kind] += 1
        taken[kind] += got[:15] != vals or got[16] != at + (2 if t else 4) | t
        if want != got:
            bad[kind].append((code.hex(), [(k, "mem", "MEM") if k == 17 else (k, x, y) for k, (x, y) in enumerate(zip(want, got)) if x != y]))
print("ran", sum(ran.values()), dict(ran))
for k, v in faults.items():
    print("fault", k, len(v), sorted(v)[:14])
print("errors", dict(errors))
print("retried on a fresh Unicorn", retried)
print("changed state", dict(taken))
print("unicorn faults", dict(skipped), "| rejected by translator", dict(rejected))
for k, v in bad.items():
    print("FAIL", k, len(v), [(x, [(i, *(hex(z) if isinstance(z, int) else z for z in p)) for i, *p in d]) for x, d in v[:3]])
print("OK" if not bad else f"{sum(map(len, bad.values()))} mismatches")
sys.exit(bool(bad))
