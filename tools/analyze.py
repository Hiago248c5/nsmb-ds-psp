"""Find ARM9 code by following control flow; report size and overlay ambiguity."""
import bisect, collections, os, struct, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from ndsrom import Rom, blz_decompress, u32


class Module:
    def __init__(self, name, base, data, bss=0, init=None):
        self.name, self.base, self.data = name, base, data
        self.end, self.bss_end, self.init = base + len(data), base + len(data) + bss, init
        self.insns = {}    # address -> 4 (ARM) or 2 (Thumb)
        self.funcs = set()  # (address, thumb)

    def has(self, a):
        return self.base <= a < self.end


def load_modules(rom):
    raw = rom.arm9_raw()
    p = next(i - 0x1C for i in range(0, len(raw) - 8, 4)
             if u32(raw, i) == 0xDEC00621 and u32(raw, i + 4) == 0x2106C0DE)
    lst, lst_end, src, _, _, comp_end, _ = struct.unpack_from("<7I", raw, p)
    ram = rom.arm9_ram
    a9 = blz_decompress(raw[:comp_end - ram]) if comp_end else raw
    mods = [Module("arm9", ram, a9[:src - ram])]
    for i, o in enumerate(range(lst - ram, lst_end - ram, 12)):
        base, size, bss = struct.unpack_from("<3I", a9, o)
        mods.append(Module(f"auto{i}", base, a9[src - ram:src - ram + size], bss))
        src += size
    mods += [Module(f"ov{o['id']}", o["ram"], o["data"], o["bss"], o["init"]) for o in rom.overlays9()]
    return mods


def sx(v, bits):
    return (v & (1 << bits) - 1) - ((v >> bits - 1 & 1) << bits)


def table_size(m, a):
    """Entries of an 'add<cond> pc, pc, rN, lsl #2' table: the bound of the cmp before an 'addls',
    or else the run of branches that forms the table."""
    n = 0
    while m.has(a + 11 + 4 * n) and m.data[a + 11 + 4 * n - m.base] == 0xEA:
        n += 1
    if u32(m.data, a - m.base) >> 28 == 9:
        for p in range(a - 4, max(m.base, a - 32) - 1, -4):
            w = u32(m.data, p - m.base)
            if w & 0x0FF00F00 == 0x03500000:
                return (w & 0xFF) + 1
    return n


def table_targets(m, a):
    prev = u32(m.data, a - 4 - m.base) if m.has(a - 4) else 0
    r = prev & 15
    if prev == 0xE0800080 | r << 16 | r << 12 | r:   # rN *= 3 first: a jump into an unrolled 3-instruction loop
        return [a + 8 + 12 * k for k in range(33) if m.has(a + 8 + 12 * k)]
    return [a + 8 + 4 * k for k in range(table_size(m, a))]


class Analyzer:
    def __init__(self, mods):
        self.mods, self.static = mods, [m for m in mods if not m.name.startswith("ov")]
        self.ovs = [m for m in mods if m.name.startswith("ov")]
        self.work, self.calls = [], collections.Counter()
        self.ambiguous, self.missing, self.indirect, self.tables = [], [], 0, 0

    def push(self, m, a, thumb, func=True):
        if func:
            m.funcs.add((a, thumb))
        self.work.append((m, a, thumb))

    def target(self, m, site, a, thumb, func):
        a &= ~1 if thumb else ~3
        if m.has(a):
            return self.push(m, a, thumb, func)
        for s in self.static:
            if s.has(a):
                self.calls["static"] += 1
                return self.push(s, a, thumb)
        c = [o for o in self.ovs if o.has(a)]
        self.calls["one overlay" if len(c) == 1 else "many overlays" if c else "nowhere"] += 1
        if len(c) == 1:
            self.push(c[0], a, thumb)
        elif c:
            self.ambiguous.append((m.name, site, a, len(c)))
            for o in c:   # any of them may be loaded: take each one that has a function there
                if a in o.insns or thumb or o.has(a + 3) and (u32(o.data, a - o.base) >> 16 == 0xE92D or plausible(o, a)):
                    self.push(o, a, thumb)
        else:
            self.missing.append((m.name, site, a))

    def run(self):
        while self.work:
            m, a, thumb = self.work.pop()
            (self.thumb if thumb else self.arm)(m, a)

    def table(self, m, targets):
        self.tables += 1
        self.work += [(m, t, False) for t in targets]

    def arm(self, m, a):
        limit = None
        while m.has(a) and m.has(a + 3) and a not in m.insns:
            w = u32(m.data, a - m.base)
            m.insns[a] = 4
            cond = w >> 28
            if cond == 15:
                if w >> 25 & 7 == 5:
                    self.target(m, a, a + 8 + sx(w, 24) * 4 + (w >> 23 & 2), True, True)
            elif w >> 25 & 7 == 5:
                link = w >> 24 & 1
                self.target(m, a, a + 8 + sx(w, 24) * 4, False, bool(link))
                if not link and cond == 14:
                    return
            elif w & 0x0FFFFFD0 == 0x012FFF10:
                link = w >> 5 & 1
                self.indirect += bool(link) or w & 15 != 14
                link = link or m.has(a - 4) and u32(m.data, a - 4 - m.base) == 0xE1A0E00F   # mov lr, pc; bx
                if not link and cond == 14:
                    return
            elif w & 0x0FF00000 == 0x03500000:
                limit = w & 0xFF if not w & 0xF00 else None
            elif w & 0x0FFFFFF0 == 0x008FF100:   # add<cond> pc, pc, rN, lsl #2
                self.table(m, table_targets(m, a))
            elif (w >> 26 & 3 == 0 and w >> 12 & 15 == 15 and w >> 23 & 3 != 2 and w & 0x90 != 0x90
                  or w & 0x0C10F000 == 0x0410F000 or w & 0x0E108000 == 0x08108000):
                if cond == 14:
                    return
            a += 4

    def thumb(self, m, a):
        while m.has(a) and m.has(a + 1) and a not in m.insns:
            h = struct.unpack_from("<H", m.data, a - m.base)[0]
            m.insns[a] = 2
            if h >> 12 == 13 and h >> 8 & 15 < 14:
                self.target(m, a, a + 4 + sx(h, 8) * 2, True, False)
            elif h >> 11 == 0x1C:
                return self.target(m, a, a + 4 + sx(h, 11) * 2, True, False)
            elif h >> 11 == 0x1E and m.has(a + 3):
                l = struct.unpack_from("<H", m.data, a + 2 - m.base)[0]
                if l >> 11 in (0x1F, 0x1D):
                    m.insns[a + 2] = 2
                    t = a + 4 + (sx(h, 11) << 12) + ((l & 0x7FF) << 1)
                    self.target(m, a, t, l >> 11 == 0x1F, True)
                    a += 2
            elif h >> 8 == 0x47:
                self.indirect += h >> 3 & 15 != 14
                if not h >> 7 & 1:
                    return
            elif h >> 8 == 0xBD or h & 0xFF87 == 0x4687:
                return
            a += 2


def plausible(m, a):
    """Does ARM code at a decode cleanly up to an unconditional return or branch?"""
    import armc
    for i in range(400):
        if not m.has(a + 3):
            return False
        w = u32(m.data, a - m.base)
        if a in m.insns:
            return i > 0
        if (i == 0 and w >> 28 != 14) or w >> 28 == 15 and w >> 25 & 7 != 5 or not w >> 20 or armc.arm(w, a) is None:
            return False
        if w >> 24 == 0xEA or w == 0xE12FFF1E or w & 0xFFFFFFF0 == 0xE12FFF10 or w & 0xFE108000 == 0xE8108000:
            return True
        a += 4
    return False


def plausible_thumb(m, a):
    """The same for Thumb code: tiny functions and jump stubs that do not begin with a push."""
    import armc
    for i in range(200):
        if not m.has(a + 3):
            return False
        h, nxt = struct.unpack_from("<2H", m.data, a - m.base)
        if a in m.insns:
            return i > 0 and m.insns[a] == 2
        if not h or armc.thumb(h, a, nxt)[0] is None:
            return False
        if h >> 8 == 0xBD or h >> 7 == 0x8E or h >> 11 == 0x1C:
            return True
        a += 4 if h >> 11 == 0x1E else 2
    return False


def in_table(an, m, o):
    """Is the word before or after this one a pointer to a known function, as in a table of methods?"""
    for q in (o - 4, o + 4):
        v = u32(m.data, q) if 0 <= q < len(m.data) - 3 and not m.insns.get(m.base + q) else 0
        if any(t.has(v & ~1) and (v & ~1, bool(v & 1)) in t.funcs for t in ([m] + an.static if v else [])):
            return True
    return False


def pointer_seeds(an):
    """Words that look like pointers to a function (vtables, callbacks)."""
    found = 0
    for m in an.mods:
        for o in range(0, len(m.data) - 3, 4):
            if m.insns.get(m.base + o) or m.insns.get(m.base + o + 2):
                continue
            v = u32(m.data, o)
            if not (0x01FF8000 <= v < 0x02400000):
                continue
            cands = [m] if m.has(v) else [s for s in an.static if s.has(v)] or [x for x in an.ovs if x.has(v)]
            for t in cands:
                a, thumb = v & ~1, bool(v & 1)
                if v & 3 == 2 or a in t.insns or not t.has(a + 3):
                    continue
                w = u32(t.data, a - t.base) if not a & 3 else 0
                h = struct.unpack_from("<H", t.data, a - t.base)[0]
                if (thumb and (h >> 9 == 0x5A or in_table(an, m, o) and plausible_thumb(t, a))) or (not thumb and (w >> 16 == 0xE92D or plausible(t, a))):
                    an.push(t, a, thumb)
                    found += 1
    return found


if __name__ == "__main__":
    rom = Rom(sys.argv[1])
    mods = load_modules(rom)
    for m in mods[:6]:
        print(f"{m.name:6} {m.base:#x}-{m.end:#x} bss_end={m.bss_end:#x}")
    an = Analyzer(mods)
    an.push(mods[0], rom.arm9_entry, False)
    for m in an.ovs:
        for p in range(m.init[0], m.init[1], 4):
            v = u32(m.data, p - m.base) if m.has(p) else 0
            if m.has(v):
                an.push(m, v & ~1, bool(v & 1))
    an.run()
    print("direct flow only:", sum(len(m.insns) for m in mods), "instructions")
    while (n := pointer_seeds(an)):
        an.run()
        print("  pointer seeds added", n)
    arm = sum(v == 4 for m in mods for v in m.insns.values())
    thumb = sum(v == 2 for m in mods for v in m.insns.values())
    code = arm * 4 + thumb * 2
    total = sum(len(m.data) for m in mods)
    print(f"ARM={arm} Thumb={thumb} functions={sum(len(m.funcs) for m in mods)}")
    print(f"code={code:#x} of {total:#x} loaded bytes ({100 * code / total:.1f}%)")
    print("cross-module direct branches:", dict(an.calls), "indirect sites:", an.indirect, "jump tables:", an.tables)
    print("ambiguous sample:", [(n, hex(s), hex(t), c) for n, s, t, c in an.ambiguous[:8]])
    print("nowhere sample:", [(n, hex(s), hex(t)) for n, s, t in an.missing[:8]])
