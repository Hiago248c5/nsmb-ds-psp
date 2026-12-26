"""Generate C for every ARM9 function: recomp.py rom.nds outdir [extra_seeds.txt]"""
import collections, os, re, struct, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import armc
from analyze import Analyzer, load_modules, pointer_seeds, table_targets
from ndsrom import Rom, u32

CHUNK = 0x8000   # bytes of game code per C file: fixed address ranges, so a new function rebuilds one file


def decode(m, a, thumb):
    if not thumb:
        ins = armc.arm(u32(m.data, a - m.base), a)
        if ins and ins.kind == "leave" and m.has(a - 4) and u32(m.data, a - 4 - m.base) == 0xE1A0E00F:
            ins.link = True   # 'mov lr, pc' then a jump is a call
        return ins, 4
    h = struct.unpack_from("<H", m.data, a - m.base)[0]
    n = struct.unpack_from("<H", m.data, a + 2 - m.base)[0] if m.has(a + 3) else 0
    return armc.thumb(h, a, n)


def is_table(m, a, thumb):
    return not thumb and u32(m.data, a - m.base) & 0x0FFFFFF0 == 0x008FF100


def is_return(m, a, thumb):
    w = u32(m.data, a - m.base) if not thumb else struct.unpack_from("<H", m.data, a - m.base)[0]
    if thumb:
        return w >> 8 == 0xBD or w == 0x4770 or w == 0x46F7
    w &= 0x0FFFFFFF
    return w in (0x012FFF1E, 0x01A0F00E, 0x01B0F00E) or w & 0x0E108000 == 0x08108000 or w & 0x0FFFF000 == 0x049DF000


def walk(m, entry, thumb, entries):
    """Instructions reachable from entry without entering another function."""
    seen, work = {}, [entry]
    while work:
        a = work.pop()
        while a not in seen and m.has(a) and (a == entry or (a, thumb) not in entries):
            ins, size = decode(m, a, thumb)
            seen[a] = (ins, size)
            if ins is None:
                break
            if ins.kind == "jump":
                t = ins.target & ~1
                if m.has(t):
                    work.append(t)
            if ins.kind == "leave" and is_table(m, a, thumb):
                work += table_targets(m, a)
            if ins.kind in ("jump", "leave") and ins.cond == "1" and not ins.link:
                break
            a += size
    return seen


def split_shared(m):
    """Code reached by two functions becomes a function of its own."""
    entries, work, owner, body = set(m.funcs), list(m.funcs), {}, {}
    while work:
        f = work.pop()
        body[f] = walk(m, *f, entries)
        clash = [a for a in body[f] if owner.get((a, f[1]), f) != f]
        if clash:
            preds = {a + s for a, (i, s) in body[f].items() if i and not (i.kind in ("jump", "leave") and i.cond == "1" and not i.link)}
            shared, new = set(clash), set()
            for a in clash:   # keep only the first address of each shared run
                if a not in {x + body[f][x][1] for x in shared} or a not in preds:
                    new.add((a, f[1]))
            for a, (i, _) in body[f].items():
                if a not in shared and i and i.kind == "jump" and i.target & ~1 in shared:
                    new.add((i.target & ~1, f[1]))
            redo = {owner[k] for k in new} | {f}
            entries |= new
            for g in redo:
                for a in body.pop(g, {}):
                    if owner.get((a, g[1])) == g:
                        del owner[a, g[1]]
            work += [x for x in redo | new if x not in work]
        else:
            for a in body[f]:
                owner[a, f[1]] = f
    return body


SET = re.compile(r"c->([nzcv]) = [^;]*; ")
ALL = frozenset("nzcv")


def flag_use(i):
    """(flags read, flags written) by one translated instruction."""
    if "cpsr" in i.body or "swi(" in i.body:
        return ALL, frozenset()
    reads = frozenset(re.findall(r"c->([nzcv])\b(?! = )", i.cond + " " + i.body))
    return reads, frozenset(SET.findall(i.body)) if i.cond == "1" else frozenset()


def drop_dead_flags(m, thumb, body, stats):
    """Remove flag results nobody reads. The ABI does not carry flags across calls and returns;
    startup and ITCM code is hand written, so there they are kept."""
    edge = ALL if m.name in ("arm9", "auto0") else frozenset()
    live, info, succ = {}, {}, {}
    for a, (i, size) in body.items():
        if i is None:
            continue
        info[a] = flag_use(i)
        out = []
        if i.kind == "jump":
            out.append(i.target & ~1)
        elif is_table(m, a, thumb):
            out += table_targets(m, a)
        if not (i.kind in ("jump", "leave") and i.cond == "1" and not i.link):
            out.append(a + size)
        succ[a] = out
    changed, order = True, sorted(info, reverse=True)
    while changed:
        changed = False
        for a in order:
            i = body[a][0]
            after = frozenset().union(*(live.get(t, frozenset()) if t in info else ALL for t in succ[a]))
            if i.link:
                if i.cond == "1" and after and not edge:
                    stats.setdefault("flags read after a call", set()).add(hex(a))
                after |= edge
            elif i.kind == "leave":
                after |= edge
            reads, writes = info[a]
            new = reads | (after - writes)
            if new != live.get(a):
                live[a], changed = new, True
    for a in info:
        i = body[a][0]
        after = frozenset().union(*(live.get(t, frozenset()) if t in info else ALL for t in succ[a]))
        if i.link or i.kind == "leave":
            after |= edge
        i.body = SET.sub(lambda x: x.group(0) if x.group(1) in after else "", i.body)


REG = re.compile(r"c->(?:r\[(\d+)\]|([nzcv])\b)")
WRITE = re.compile(r"c->(?:r\[(\d+)\]|([nzcv])\b)\s*(?:[-+|&^]|<<|>>)?=(?!=)")
WHOLE = re.compile(r"(set_cpsr|get_cpsr|user_reg|swi|set_spsr|cp15_read|cp15_write)\(c\b")   # these look at the CPU themselves


LITERAL = re.compile(r"\{ u32 a = 0x([0-9a-f]+)u, o = (\d+)u; a ([+-])= o; u32 d = rd32\(a\); (c->r\[\d+\]) = d; \}")
NATIVE = {("auto2", 0x2066ec4): "send_words", ("auto0", 0x1ff8e44): "skip_model", ("arm9", 0x2019740): "late_model"}     # library routines with a part written by hand in the runtime


def plain_memory(m, body):
    """Cheaper forms of two kinds of access: constants next to the code, which never change, and the stack, which is always in main memory."""
    x = LITERAL.fullmatch(body)
    if x:
        a = int(x[1], 16) + int(x[2]) * (1 if x[3] == "+" else -1)
        return f"{x[4]} = {u32(m.data, a - m.base):#x}u;" if a % 4 == 0 and m.has(a) and m.has(a + 3) else body
    if WHOLE.search(body):
        return body
    if body.startswith("{ u32 a = c->r[13], o = "):
        body = re.sub(r"wr32\((a(?: \+ 4)?), ([^()]*)\);", r"P32(STACK(\1)) = \2;", body)
        body = re.sub(r"wr16\(a, ([^()]*)\);", r"P16(STACK(a)) = (u16)\1;", body)
        body = re.sub(r"wr8\(a, ([^()]*)\);", r"*STACK(a) = (u8)\1;", body)
        return re.sub(r"\brd32a?\((a(?: \+ 4)?)\)", r"P32(STACK(\1))", body).replace("rd16(a)", "P16(STACK(a))").replace("rd8(a)", "*STACK(a)")
    x = re.match(r"\{ u32 b = c->r\[13\], a = b \+ 0x[0-9a-f]+u; ", body)
    if x:
        rest = re.sub(r"wr32\(a \+ (\d+), ([^()]*)\);", r"P32(h + \1) = \2;", body[x.end():])
        return x[0] + "u8 *h = STACK(a); " + re.sub(r"rd32a\(a \+ (\d+)\)", r"P32(h + \1)", rest)
    return body


def regs(rx, text):
    return frozenset("R" + a if a else "F" + b for a, b in rx.findall(text))


def home(x):
    return f"c->r[{x[1:]}]" if x[0] == "R" else f"c->{x[1:]}"


class Locals:
    """Registers live in C variables inside a function, and go back to the CPU only where someone else can see it:
    calls, returns and the few helpers above. Only what was written since then is stored."""
    def __init__(self, m, thumb, body):
        self.used, writes, succ = frozenset(), {}, {}
        for a, (i, size) in body.items():
            if i is None:
                writes[a], succ[a] = frozenset(), []
                continue
            whole = WHOLE.search(i.body)
            if not whole:
                self.used |= regs(REG, i.cond + " " + i.body)
            else:
                self.used |= regs(REG, i.cond)
            writes[a] = None if (whole or i.link) and i.cond == "1" else frozenset() if whole else regs(WRITE, i.body)
            out = [i.target & ~1] if i.kind == "jump" else table_targets(m, a) if is_table(m, a, thumb) else []
            if not (i.kind in ("jump", "leave") and i.cond == "1" and not i.link):
                out = out + [a + size]
            succ[a] = [t for t in out if t in body]
        self.before = {a: frozenset() for a in body}
        work = list(body)
        while work:
            a = work.pop()
            after = self.after(a, writes)
            for t in succ[a]:
                if not after <= self.before[t]:
                    self.before[t] |= after
                    work.append(t)
        self.writes = writes

    def after(self, a, writes):
        return frozenset() if writes[a] is None else self.before[a] | writes[a]

    @staticmethod
    def store(regs):
        return "".join(f"{home(x)} = {x}; " for x in sorted(regs))

    def load(self):
        return "".join(f"{x} = {home(x)}; " for x in sorted(self.used))

    @staticmethod
    def rename(text):
        return REG.sub(lambda x: "R" + x.group(1) if x.group(1) else "F" + x.group(2), text)


class Gen:
    def __init__(self, mods):
        self.mods = mods
        self.static = [m for m in mods if not m.name.startswith("ov")]
        self.stats = collections.Counter()
        self.flags = {}

    @staticmethod
    def name(m, a, thumb):
        return f"{m.name}_{a:08x}{'t' if thumb else ''}"

    def resolve(self, m, t):
        """C function for a fixed target, or None when it has to be looked up at run time."""
        f = (t & ~1, bool(t & 1))
        for x in [m] + self.static:
            if x.has(f[0]):
                return self.name(x, *f) if f in x.body else None
        return None

    def function(self, m, f, body):
        entry, thumb = f
        T = int(thumb)
        drop_dead_flags(m, thumb, body, self.flags)
        points, labels, out = {entry}, {entry}, []
        for a, (i, size) in body.items():
            if i is None:
                continue
            if i.kind == "jump" and i.target & ~1 in body:
                labels.add(i.target & ~1)
                if i.target & ~1 <= a:
                    points.add(i.target & ~1)
            elif i.kind == "leave" and is_table(m, a, thumb):
                labels |= set(table_targets(m, a)) & set(body)
            elif i.link and a + size in body:
                points.add(a + size)
        labels |= points
        # an SWI may switch thread or wait, so execution can resume after it
        points |= {a + s for a, (i, s) in body.items() if i and "swi(" in i.body and a + s in body}
        for a in body:   # 'add rN, pc, #x' on code: saved thread contexts resume there, or 4 bytes earlier
            w = 0 if thumb else u32(m.data, a - m.base)
            if w & 0x0FFF0F00 == 0x028F0000:
                points |= {a + 8 + (w & 0xFF), a + 4 + (w & 0xFF)} & set(body) if a + 4 + (w & 0xFF) in body else set()
        labels |= points
        nm = self.name(m, entry, thumb)
        out.append(f"void {nm}(CPU *c, u32 entry) {{")
        for i, _ in body.values():
            if i:
                i.body = plain_memory(m, i.body)
        if (m.name, entry) in NATIVE:
            out.append(f"extern int {NATIVE[m.name, entry]}(CPU *c); if (entry == {entry:#x}u && {NATIVE[m.name, entry]}(c)) return;")
        L = Locals(m, thumb, body)
        if L.used:
            out.append("u32 " + ", ".join(f"{x} = {home(x)}" for x in sorted(L.used)) + ";")
        load = L.load()
        if len(points) > 1:
            out.append(f"if (__builtin_expect(entry == {entry | T:#x}u, 1)) goto L{entry:x}; switch (entry) {{" + "".join(f"case {p | T:#x}: goto L{p:x};" for p in sorted(points)) + "default: bad_entry(c, entry); return; }")
        prev = None
        for a in sorted(body):
            i, size = body[a]
            if prev is not None and prev != a:
                out.append(self.go(m, prev | T, body, False, L.after(last, L.writes)))
            last = a
            if a in labels:
                out.append(f"L{a:x}:;")
            nxt = a + size | T
            if i is None:
                out.append(L.store(L.before[a]) + f"undefined_insn(c, {a:#x}u, {u32(m.data, (a & ~3) - m.base):#x}u); return;")
                self.stats["undefined"] += 1
                prev = None
                continue
            c = L.rename(i.cond)
            whole = WHOLE.search(i.body)
            early = L.store(L.before[a])         # what is newer in the variables, before this instruction and after it
            late = "" if whole else L.store(L.before[a] | regs(WRITE, i.body))
            do = early + i.body if whole else L.rename(i.body)
            if i.kind == "next":
                s = do
                if "swi(" in s:
                    s = f"{early}c->pc = {nxt:#x}u; {i.body} if (c->pc != {nxt:#x}u || c->budget < 0) return; {load}"
                elif whole:
                    s += " " + load
            elif i.kind == "jump":
                s = self.go(m, i.target, body, i.target & ~1 <= a, L.before[a])
            elif i.kind == "call":
                fn = self.resolve(m, i.target)
                s = f"{early}c->r[14] = {nxt:#x}u; " + (f"{fn}(c, {i.target:#x}u);" if fn else f"call_indirect(c, {i.target:#x}u);")
                s += f" if (c->pc != {nxt:#x}u) return; {load}"
                self.stats["direct call" if fn else "looked-up call"] += 1
            elif is_table(m, a, thumb):
                s = do + " switch (c->pc) {" + "".join(
                    f"case {t:#x}: goto L{t:x};" for t in table_targets(m, a) if t in body) + f"}} {late}return;"
            elif not i.link and not is_return(m, a, thumb) and not thumb and u32(m.data, a - m.base) & 0x0FFFFFF0 != 0x012FFF10 and "set_cpsr" not in i.body:
                self.stats["other computed jump"] += 1
                self.flags.setdefault("computed", set()).add(f"{m.name}:{a:x}:{u32(m.data, a - m.base):08x}")
                s = do + f" {late}call_indirect(c, c->pc); return;"
            elif i.link:
                s = do + f" {late}call_indirect(c, c->pc); if (c->pc != {nxt:#x}u) return; {load}"
            elif is_return(m, a, thumb) or "set_cpsr(" in i.body:   # exception return: unwind, the thread may change
                s = do + f" {late}return;"
            else:
                s = do + f" {late}call_indirect(c, c->pc); return;"
            out.append(s if c == "1" else f"if ({c}) {{ {s} }}")
            end = i.kind in ("jump", "leave") and c == "1" and not i.link
            prev = None if end else a + size
        if prev is not None:
            out.append(self.go(m, prev | T, body, False, L.after(last, L.writes)))
        out.append("}")
        self.points[m.name] += [(p | T, nm) for p in points]
        return "\n".join(out)

    def go(self, m, t, body, back, dirty):
        a, store = t & ~1, Locals.store(dirty)
        if a in body:
            return (f"if (--c->budget < 0) {{ {store}c->pc = {t:#x}u; return; }} " if back else "") + f"goto L{a:x};"
        fn = self.resolve(m, t)
        return f"{store}{fn}(c, {t:#x}u); return;" if fn else f"{store}c->pc = {t:#x}u; call_indirect(c, {t:#x}u); return;"

    def run(self, out):
        self.points = collections.defaultdict(list)
        for m in self.mods:
            m.body = split_shared(m)
        os.makedirs(out, exist_ok=True)
        decls = [f"void {self.name(m, *f)}(CPU *c, u32 entry);" for m in self.mods for f in sorted(m.body)]
        files = collections.defaultdict(list)
        for m in self.mods:
            for f in sorted(m.body):
                files[f"{m.name}_{(f[0] - m.base) // CHUNK:02}.c"].append(self.function(m, f, m.body[f]))
        for old in os.listdir(out):
            if old.endswith(".c") and old not in files and old != "tables.c":
                os.remove(os.path.join(out, old))
        for nm, fs in files.items():
            write(os.path.join(out, nm), '#include "game.h"\n' + "\n".join(fs) + "\n")
        n = len(files)
        write(os.path.join(out, "game.h"), '#include "cpu.h"\n#include "dispatch.h"\nvoid bad_entry(CPU *c, u32 entry);\n' + "\n".join(decls) + "\n")
        self.tables(out)
        return n

    def tables(self, out):
        t = ['#include "game.h"']
        for m in self.mods:
            p = sorted(self.points[m.name])
            t.append(f"static const Entry e_{m.name}[] = {{" + ",\n".join(f"{{{a:#x}u,{f}}}" for a, f in p) + ("{0,0}" if not p else "") + "};")
            addrs = sorted(a for b in m.body.values() for a, (i, s) in b.items() if s == 4)
            step = max(1, len(addrs) // 64)
            pick = addrs[::step][:64] if m.name.startswith("ov") else []
            m.sample = {a: u32(m.data, a - m.base) for a in pick}
            t.append(f"static const u32 s_{m.name}[] = {{" + ",".join(f"{a:#x}u,{w:#x}u" for a, w in m.sample.items()) + ("0" if not pick else "") + "};")
        t.append("const Module modules[] = {")
        for m in self.mods:
            t.append(f'{{"{m.name}", {m.base:#x}u, {m.end:#x}u, e_{m.name}, {len(self.points[m.name])}, s_{m.name}, {len(m.sample)}}},')
        t.append("};\nconst int module_count = %d;" % len(self.mods))
        write(os.path.join(out, "tables.c"), "\n".join(t) + "\n")
        ovs = [m for m in self.mods if m.name.startswith("ov")]
        for m in ovs:   # would this overlay be mistaken for another one?
            for o in ovs:
                if o is not m and o.sample and all(m.has(a) and u32(m.data, a - m.base) == w for a, w in o.sample.items()):
                    print(f"  warning: {o.name} sample also matches {m.name}")


def write(path, text):
    """Leave unchanged files alone so make does not rebuild them."""
    if os.path.exists(path) and open(path).read() == text:
        return
    with open(path, "w", newline="\n") as f:
        f.write(text)


if __name__ == "__main__":
    rom = Rom(sys.argv[1])
    mods = load_modules(rom)
    an = Analyzer(mods)
    an.push(mods[0], rom.arm9_entry, False)
    for m in an.ovs:
        for p in range(m.init[0], m.init[1], 4):
            v = u32(m.data, p - m.base) if m.has(p) else 0
            if m.has(v):
                an.push(m, v & ~1, bool(v & 1))
    if len(sys.argv) > 3 and os.path.exists(sys.argv[3]):
        by = {m.name: m for m in mods}
        for line in open(sys.argv[3]):
            name, a = line.split()
            an.push(by[name], int(a, 16) & ~1, bool(int(a, 16) & 1))
    an.run()
    while pointer_seeds(an):
        an.run()
    g = Gen(mods)
    n = g.run(sys.argv[2])
    print(f"{n} files, {sum(len(m.body) for m in mods)} functions, "
          f"{sum(len(b) for m in mods for b in m.body.values())} instructions, {sum(map(len, g.points.values()))} entry points")
    print(dict(g.stats), {k: (len(v), sorted(v)[:8]) for k, v in g.flags.items()})
