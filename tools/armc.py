"""Translate one ARMv5TE or Thumb instruction to C statements."""

COND = ["c->z", "!c->z", "c->c", "!c->c", "c->n", "!c->n", "c->v", "!c->v", "(c->c && !c->z)", "(!c->c || c->z)",
        "c->n == c->v", "c->n != c->v", "(!c->z && c->n == c->v)", "(c->z || c->n != c->v)", "1", "1"]
SH = ["lsl", "lsr", "asr", "ror"]


def sx(v, bits):
    return (v & (1 << bits) - 1) - ((v >> bits - 1 & 1) << bits)


class Insn:
    """cond: C condition. body: C text. kind: next | jump | call | leave.
    jump/call have a fixed target (bit 0 = Thumb); leave sets c->pc itself."""

    def __init__(self, cond, body, kind="next", target=None, link=False):
        self.cond, self.body, self.kind, self.target, self.link = cond, body, kind, target, link


def reg(n, pc):
    return f"{pc:#x}u" if n == 15 else f"c->r[{n}]"


def shifter(w, pc, flags):
    """Operand 2 of a data-processing instruction: (setup, value, carry or None)."""
    if w >> 25 & 1:
        rot = (w >> 8 & 15) * 2
        v = w & 0xFF
        v = (v >> rot | v << 32 - rot) & 0xFFFFFFFF if rot else v
        return "", f"{v:#x}u", str(v >> 31) if rot else None
    t = w >> 5 & 3
    if w >> 4 & 1:
        s = f"u32 m = {reg(w & 15, pc + 4)}, s = {reg(w >> 8 & 15, pc + 4)} & 255; "
        return s, "ror(m, s)" if t == 3 else f"{SH[t]}_r(m, s)", f"{SH[t]}_c(m, s, c->c)"
    n = w >> 7 & 31
    s = f"u32 m = {reg(w & 15, pc)}; "
    if t == 0:
        return s, f"m << {n}" if n else "m", f"m >> {32 - n} & 1" if n else None
    if t == 1:
        return s, f"m >> {n}" if n else "0", f"m >> {(n or 32) - 1} & 1"
    if t == 2:
        return s, f"(u32)((s32)m >> {n or 31})", f"m >> {(n or 32) - 1} & 1"
    if n:
        return s, f"ror(m, {n})", f"m >> {n - 1} & 1"
    return s, "(m >> 1 | c->c << 31)", "m & 1"


NZ = "c->n = d >> 31; c->z = !d; "


def data_processing(w, pc, thumb):
    op, s, rn, rd = w >> 21 & 15, w >> 20 & 1, w >> 16 & 15, w >> 12 & 15
    setup, val, carry = shifter(w, pc, s)
    regshift = not w >> 25 & 1 and w >> 4 & 1
    b = "{ " + setup + f"u32 b = {val}; "
    if op not in (13, 15):
        b += f"u32 a = {reg(rn, pc + 4 if regshift else pc)}; "
    logical = op in (0, 1, 8, 9, 12, 13, 14, 15)
    test = 8 <= op <= 11
    to_pc = rd == 15 and not test
    fl = s and not to_pc
    if logical:
        e = {0: "a & b", 1: "a ^ b", 8: "a & b", 9: "a ^ b", 12: "a | b", 13: "b", 14: "a & ~b", 15: "~b"}[op]
        b += f"u32 d = {e}; "
        if fl:
            b += (f"c->c = {carry}; " if carry is not None else "") + NZ
    else:
        x, y, ci = {2: ("a", "b", None), 3: ("b", "a", None), 4: ("a", "b", None), 5: ("a", "b", "+"),
                    6: ("a", "b", "-"), 7: ("b", "a", "-"), 10: ("a", "b", None), 11: ("a", "b", None)}[op]
        if op in (4, 11, 5):
            b += f"u32 d = {x} + {y}{' + c->c' if ci else ''}; "
            if fl:
                cy = f"(u32)(((u64){x} + {y} + c->c) >> 32)" if ci else f"d < {x}"
                b += f"c->c = {cy}; c->v = (~({x} ^ {y}) & ({x} ^ d)) >> 31; " + NZ
        else:
            b += f"u32 d = {x} - {y}{' - !c->c' if ci else ''}; "
            if fl:
                cy = f"(u64){x} >= (u64){y} + !c->c" if ci else f"{x} >= {y}"
                b += f"c->c = {cy}; c->v = (({x} ^ {y}) & ({x} ^ d)) >> 31; " + NZ
    if to_pc:
        if s:
            return b + "set_cpsr(c, c->spsr, 0xFFFFFFFFu); c->pc = c->pc & 1 ? d | 1 : d & ~3u; }", "leave"
        return b + ("c->pc = d | 1; }" if thumb else "c->pc = d & ~3u; }"), "leave"
    return b + ("}" if test else f"c->r[{rd}] = d; }}"), "next"


def load_store(w, pc, off):
    """LDR, STR, LDRB, STRB with offset expression off."""
    rn, rd, load, byte = w >> 16 & 15, w >> 12 & 15, w >> 20 & 1, w >> 22 & 1
    pre, up, wb = w >> 24 & 1, w >> 23 & 1, w >> 21 & 1
    b = f"{{ u32 a = {reg(rn, pc)}, o = {off}; "
    if pre:
        b += f"a {'+' if up else '-'}= o; "
    after = f"c->r[{rn}] = a{'' if pre else (' + o' if up else ' - o')}; " if (wb or not pre) and rn != 15 else ""
    if load:
        b += f"u32 d = {'rd8' if byte else 'rd32'}(a); " + after
        if rd == 15:
            return b + "c->pc = d & 1 ? d : d & ~3u; }", "leave"
        return b + f"c->r[{rd}] = d; }}", "next"
    return b + f"{'wr8' if byte else 'wr32'}(a, {reg(rd, pc + 4)}); " + after + "}", "next"


def misc_load_store(w, pc):
    rn, rd, load, sh = w >> 16 & 15, w >> 12 & 15, w >> 20 & 1, w >> 5 & 3
    pre, up, wb = w >> 24 & 1, w >> 23 & 1, w >> 21 & 1
    off = f"{(w >> 4 & 0xF0) | (w & 15)}u" if w >> 22 & 1 else reg(w & 15, pc)
    b = f"{{ u32 a = {reg(rn, pc)}, o = {off}; "
    if pre:
        b += f"a {'+' if up else '-'}= o; "
    after = f"c->r[{rn}] = a{'' if pre else (' + o' if up else ' - o')}; " if (wb or not pre) and rn != 15 else ""
    if load:
        e = {1: "rd16(a)", 2: "(u32)(s32)(s8)rd8(a)", 3: "(u32)(s32)(s16)rd16(a)"}[sh]
        return b + f"u32 d = {e}; {after}c->r[{rd}] = d; }}"
    if sh == 1:
        return b + f"wr16(a, {reg(rd, pc + 4)}); {after}}}"
    if rd & 1:
        return None
    if sh == 2:
        return b + f"u32 d = rd32a(a), e = rd32a(a + 4); {after}c->r[{rd}] = d; c->r[{rd + 1}] = e; }}"
    return b + f"wr32(a, c->r[{rd}]); wr32(a + 4, {reg(rd + 1, pc + 4)}); {after}}}"


def block_transfer(w, pc):
    rn, load, wb, s = w >> 16 & 15, w >> 20 & 1, w >> 21 & 1, w >> 22 & 1
    up, pre, lst = w >> 23 & 1, w >> 24 & 1, w & 0xFFFF
    regs = [i for i in range(16) if lst >> i & 1]
    if not regs or rn == 15:
        return None, "next"
    size = 4 * len(regs)
    start = (4 if pre else 0) if up else (-size if pre else 4 - size)
    b = f"{{ u32 b = c->r[{rn}], a = b + {start & 0xFFFFFFFF:#x}u; "
    new = f"b {'+' if up else '-'} {size}"
    user = s and not (load and 15 in regs)

    def r(i):
        return f"*user_reg(c, {i})" if user else f"c->r[{i}]"
    if load:
        # ARMv5: with the base in the list, writeback wins if it is the only register or not the last one
        # user-bank loads with writeback are unpredictable; the OS thread switch needs the loaded value
        keep = wb and (rn not in regs or not user and (regs == [rn] or regs[-1] != rn))
        for k, i in enumerate(regs):
            b += f"u32 t{i} = rd32a(a + {4 * k}); " if i in (rn, 15) else f"{r(i)} = rd32a(a + {4 * k}); "
        if rn in regs:
            b += f"{r(rn)} = t{rn}; "
        if keep:
            b += f"c->r[{rn}] = {new}; "
        if 15 in regs:
            if s:
                return b + "set_cpsr(c, c->spsr, 0xFFFFFFFFu); c->pc = c->pc & 1 ? t15 | 1 : t15 & ~3u; }", "leave"
            return b + "c->pc = t15 & 1 ? t15 : t15 & ~3u; }", "leave"
        return b + "}", "next"
    for k, i in enumerate(regs):
        b += f"wr32(a + {4 * k}, {f'{pc + 4:#x}u' if i == 15 else r(i)}); "
    return b + (f"c->r[{rn}] = {new}; " if wb else "") + "}", "next"


def multiply(w):
    op, s = w >> 21 & 7, w >> 20 & 1
    rd, rn, rs, rm = w >> 16 & 15, w >> 12 & 15, w >> 8 & 15, w & 15
    if op < 2:
        b = f"{{ u32 d = c->r[{rm}] * c->r[{rs}]{f' + c->r[{rn}]' if op else ''}; c->r[{rd}] = d; "
        return b + (NZ if s else "") + "}"
    if op < 4:
        return None
    t = "(u64)(s64)(s32)" if op & 2 else "(u64)"
    b = f"{{ u64 x = {t}c->r[{rm}] * {t}c->r[{rs}]"
    if op & 1:
        b += f" + ((u64)c->r[{rd}] << 32 | c->r[{rn}])"
    b += f"; c->r[{rn}] = (u32)x; c->r[{rd}] = (u32)(x >> 32); "
    return b + ("c->n = (u32)(x >> 63); c->z = !x; " if s else "") + "}"


def dsp(w):
    op, x, y = w >> 21 & 3, w >> 5 & 1, w >> 6 & 1
    rd, rn, rs, rm = w >> 16 & 15, w >> 12 & 15, w >> 8 & 15, w & 15

    def half(r, top):
        return f"(s32)(s16)(c->r[{r}]{' >> 16' if top else ''})"
    acc = "{ s64 t = (s64)(s32)p + (s32)c->r[%d]; if (t != (s32)t) c->q = 1; c->r[%d] = (u32)t; } }" % (rn, rd)
    if op == 1:
        b = f"{{ u32 p = (u32)(((s64)(s32)c->r[{rm}] * {half(rs, y)}) >> 16); "
        return b + (f"c->r[{rd}] = p; }}" if x else acc)
    b = f"{{ u32 p = (u32)({half(rm, x)} * {half(rs, y)}); "
    if op == 0:
        return b + acc
    if op == 3:
        return b + f"c->r[{rd}] = p; }}"
    return b + (f"u64 t = ((u64)c->r[{rd}] << 32 | c->r[{rn}]) + (u64)(s64)(s32)p; "
                f"c->r[{rn}] = (u32)t; c->r[{rd}] = (u32)(t >> 32); }}")


def arm(w, a):
    """Returns Insn, or None if the word is not a valid instruction."""
    pc, cc = (a + 8) & 0xFFFFFFFF, w >> 28
    cond = COND[cc]
    if cc == 15:
        if w >> 25 & 7 == 5:
            return Insn("1", "", "call", (pc + sx(w, 24) * 4 + (w >> 23 & 2) & 0xFFFFFFFF) | 1, True)
        return Insn("1", "") if w & 0x0D70F000 == 0x0550F000 else None
    top = w >> 25 & 7
    if top == 5:
        link = bool(w >> 24 & 1)
        return Insn(cond, "", "call" if link else "jump", pc + sx(w, 24) * 4 & 0xFFFFFFFF, link)
    if top == 4:
        b, k = block_transfer(w, pc)
        return b and Insn(cond, b, k)
    if top in (2, 3):
        if top == 3 and w >> 4 & 1:
            return None
        if top == 2:
            off = f"{w & 0xFFF}u"
        else:
            setup, off, _ = shifter(w & ~(1 << 25), pc, False)
            off = off.replace("m", reg(w & 15, pc)) if "ror(" not in off else f"ror({reg(w & 15, pc)}, {w >> 7 & 31})"
            off = off.replace("(s32)c->", "(s32)c->")
        b, k = load_store(w, pc, off)
        return Insn(cond, b, k)
    if top == 7:
        if w >> 24 & 1:
            return Insn(cond, f"swi(c, {w >> 16 & 0xFF:#x});")
        if w & 0xF10 == 0xF10:
            op = (w >> 21 & 7) << 12 | (w >> 16 & 15) << 8 | (w & 15) << 4 | w >> 5 & 7
            rd = w >> 12 & 15
            if w >> 20 & 1:
                return Insn(cond, f"cp15_read(c, {op:#x});" if rd == 15 else f"c->r[{rd}] = cp15_read(c, {op:#x});")
            return Insn(cond, f"cp15_write(c, {op:#x}, {reg(rd, pc + 4)});")
        return None
    if top == 6:
        return None
    if top == 0 and w & 0x90 == 0x90:
        if w & 0x60:
            b = misc_load_store(w, pc)
        elif w & 0x0F000000 == 0:
            b = multiply(w)
        elif w & 0x0FB00FF0 == 0x01000090:
            sz = "8" if w >> 22 & 1 else "32"
            b = f"{{ u32 a = c->r[{w >> 16 & 15}], d = rd{sz}(a); wr{sz}(a, c->r[{w & 15}]); c->r[{w >> 12 & 15}] = d; }}"
        else:
            b = None
        return b and Insn(cond, b)
    if w >> 23 & 3 == 2 and not w >> 20 & 1:      # miscellaneous space
        spsr = w >> 22 & 1
        if w & 0x02000000 or w & 0xF0 == 0:
            if w >> 21 & 1:
                mask = sum(0xFF << 8 * i for i in range(4) if w >> 16 + i & 1)
                _, v, _ = shifter(w, pc, False) if w >> 25 & 1 else ("", reg(w & 15, pc), None)
                return Insn(cond, f"set_{'spsr' if spsr else 'cpsr'}(c, {v}, {mask:#x}u);")
            return None if w >> 25 & 1 else Insn(cond, f"c->r[{w >> 12 & 15}] = {'c->spsr' if spsr else 'get_cpsr(c)'};")
        kind, op, rm = w >> 4 & 15, w >> 21 & 3, w & 15
        if kind & 9 == 8:
            return Insn(cond, dsp(w))
        if kind in (1, 3) and op == 1:
            b = f"{{ u32 t = {reg(rm, pc)}; "
            b += f"c->r[14] = {a + 4:#x}u; " if kind == 3 else ""
            return Insn(cond, b + "c->pc = t & 1 ? t : t & ~3u; }", "leave", None, kind == 3)
        if kind == 1 and op == 3:
            return Insn(cond, f"c->r[{w >> 12 & 15}] = clz(c->r[{rm}]);")
        if kind == 5:
            rn, rd = w >> 16 & 15, w >> 12 & 15
            y = f"(s32)c->r[{rn}]"
            y = f"(s32)sat(c, 2 * (s64){y})" if op & 2 else y
            return Insn(cond, f"{{ s32 y = {y}; c->r[{rd}] = sat(c, (s64)(s32)c->r[{rm}] {'-' if op & 1 else '+'} y); }}")
        return None
    b, k = data_processing(w, pc, False)
    return Insn(cond, b, k)


def thumb(h, a, nxt=0):
    """nxt: the following halfword, for BL/BLX. Returns (Insn or None, size)."""
    pc, AL = (a + 4) & 0xFFFFFFFF, 0xE << 28
    d, s, top = h & 7, h >> 3 & 7, h >> 11

    def dp(op, S, rn, rd, op2, imm=False):
        b, k = data_processing(AL | imm << 25 | op << 21 | S << 20 | rn << 16 | rd << 12 | op2, pc, True)
        return Insn("1", b, k), 2

    def ls(w, base_pc=pc):
        b, k = load_store(AL | w, base_pc, f"{w & 0xFFF}u" if not w >> 25 & 1 else reg(w & 15, pc))
        return Insn("1", b, k), 2
    if top < 3:
        return dp(13, 1, 0, d, (h >> 6 & 31) << 7 | top << 5 | s)
    if top == 3:
        return dp(2 if h >> 9 & 1 else 4, 1, s, d, h >> 6 & 7, bool(h >> 10 & 1))
    if top < 8:
        r = h >> 8 & 7
        return dp({4: 13, 5: 10, 6: 4, 7: 2}[top], 1, r, r, h & 0xFF, True)
    if h >> 10 == 0x10:
        op = h >> 6 & 15
        if op in (2, 3, 4, 7):
            return dp(13, 1, 0, d, s << 8 | {2: 0, 3: 1, 4: 2, 7: 3}[op] << 5 | 0x10 | d)
        if op == 9:
            return dp(3, 1, s, d, 0, True)
        if op == 13:
            return Insn("1", multiply(1 << 20 | d << 16 | d << 8 | s)), 2
        return dp({0: 0, 1: 1, 5: 5, 6: 6, 8: 8, 10: 10, 11: 11, 12: 12, 14: 14, 15: 15}[op], 1, d, d, s)
    if h >> 10 == 0x11:
        op, rd, rm = h >> 8 & 3, h >> 4 & 8 | d, h >> 3 & 15
        if op == 3:
            link = h >> 7 & 1
            b = f"{{ u32 t = {reg(rm, pc)}; " + (f"c->r[14] = {a + 3:#x}u; " if link else "")
            return Insn("1", b + "c->pc = t & 1 ? t : t & ~3u; }", "leave", None, bool(link)), 2
        return dp({0: 4, 1: 10, 2: 13}[op], int(op == 1), rd, rd, rm)
    if top == 9:
        return ls(0x05900000 | 15 << 16 | (h >> 8 & 7) << 12 | (h & 0xFF) * 4, pc & ~3)
    if h >> 12 == 5:
        op, rm = h >> 9 & 7, h >> 6 & 7
        if op in (0, 2, 4, 6):
            return ls(0x07800000 | (op >> 2) << 20 | (op >> 1 & 1) << 22 | s << 16 | d << 12 | rm)
        sh, load = {1: (1, 0), 3: (2, 1), 5: (1, 1), 7: (3, 1)}[op]
        return Insn("1", misc_load_store(AL | 0x01800090 | load << 20 | s << 16 | d << 12 | sh << 5 | rm, pc)), 2
    if h >> 13 == 3:
        byte = h >> 12 & 1
        return ls(0x05800000 | byte << 22 | (h >> 11 & 1) << 20 | s << 16 | d << 12 | (h >> 6 & 31) * (1 if byte else 4))
    if h >> 12 == 8:
        o = (h >> 6 & 31) * 2
        return Insn("1", misc_load_store(AL | 0x01C000B0 | (h >> 11 & 1) << 20 | s << 16 | d << 12 | (o & 0xF0) << 4 | o & 15, pc)), 2
    if h >> 12 == 9:
        return ls(0x05800000 | (h >> 11 & 1) << 20 | 13 << 16 | (h >> 8 & 7) << 12 | (h & 0xFF) * 4)
    if h >> 12 == 10:
        rd, o = h >> 8 & 7, (h & 0xFF) * 4
        return Insn("1", f"c->r[{rd}] = " + (f"c->r[13] + {o};" if h >> 11 & 1 else f"{(pc & ~3) + o:#x}u;")), 2
    if h >> 8 == 0xB0:
        return Insn("1", f"c->r[13] {'-' if h >> 7 & 1 else '+'}= {(h & 127) * 4};"), 2
    if h >> 9 in (0x5A, 0x5E):
        pop = h >> 11 & 1
        lst = h & 0xFF | (h >> 8 & 1) << (15 if pop else 14)
        b, k = block_transfer(AL | (0x08BD0000 if pop else 0x092D0000) | lst, pc)
        return b and Insn("1", b, k), 2
    if h >> 12 == 12:
        r, lst = h >> 8 & 7, h & 0xFF
        load = h >> 11 & 1
        b, k = block_transfer(AL | 0x08800000 | load << 20 | (not (load and lst >> r & 1)) << 21 | r << 16 | lst, pc)
        return b and Insn("1", b, k), 2
    if h >> 12 == 13:
        cc = h >> 8 & 15
        if cc == 15:
            return Insn("1", f"swi(c, {h & 0xFF:#x});"), 2
        return (Insn(COND[cc], "", "jump", (pc + sx(h, 8) * 2 & 0xFFFFFFFF) | 1) if cc < 14 else None), 2
    if top == 0x1C:
        return Insn("1", "", "jump", (pc + sx(h, 11) * 2 & 0xFFFFFFFF) | 1), 2
    if top == 0x1E and nxt >> 11 in (0x1F, 0x1D):
        t = pc + (sx(h, 11) << 12) + ((nxt & 0x7FF) << 1) & 0xFFFFFFFF
        return Insn("1", "", "call", t | 1 if nxt >> 11 == 0x1F else t & ~3, True), 4
    return None, 2
