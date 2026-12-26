"""Draw the 2D layers of a stopped game from build/view.bin. A debugging aid: no 3D, windows, blending or rotation."""
import struct, sys
from PIL import Image
d = open("build/view.bin", "rb").read()
io, pal, oam = d[:0x2000], d[0x2000:0x2800], d[0x2800:0x3000]
raw = d[0x3000:0x3000 + 0xA4000]
o = 0x3000 + 0xA4000
abg, bbg, aobj, bobj = d[o:o + 0x80000], d[o + 0x80000:o + 0xA0000], d[o + 0xA0000:o + 0xE0000], d[o + 0xE0000:o + 0x100000]
u16 = lambda b, a: b[a] | b[a + 1] << 8 if a + 1 < len(b) else 0
u32 = lambda b, a: u16(b, a) | u16(b, a + 2) << 16
rgb = lambda c: ((c & 31) * 255 // 31, (c >> 5 & 31) * 255 // 31, (c >> 10 & 31) * 255 // 31)
OFF = [0, 0x20000, 0x40000, 0x60000, 0x80000, 0x90000, 0x94000, 0x98000, 0xA0000]
CNT = [io[0x240 + i] for i in range(7)] + [io[0x248], io[0x249]]


def extpal(kind):
    """Extended palette memory: A BG, A OBJ, B BG, B OBJ."""
    for i, v in enumerate(CNT):
        if not v & 0x80:
            continue
        m, s = v & 7, v >> 3 & 3
        if kind == "abg" and i == 4 and m == 4:
            return raw[OFF[4]:OFF[4] + 0x8000]
        if kind == "abg" and i in (5, 6) and m == 4:
            return bytes(0x4000 * (s & 1)) + raw[OFF[i]:OFF[i] + 0x4000] + bytes(0x4000)
        if kind == "aobj" and i in (5, 6) and m == 5 or kind == "bobj" and i == 8 and m == 3 or kind == "bbg" and i == 7 and m == 2:
            return raw[OFF[i]:OFF[i] + 0x8000]
    return bytes(0x8000)


def screen(base, bg, obj, p, oa, ext_bg, ext_obj):
    disp = u32(io, base)
    img = Image.new("RGB", (256, 192), rgb(u16(p, 0)))
    px, mode = img.load(), disp & 7
    cbase, sbase = ((disp >> 24 & 7) * 0x10000, (disp >> 27 & 7) * 0x10000) if not base else (0, 0)
    order = []
    for n in range(4):
        if disp >> 8 + n & 1 and not (n == 0 and not base and disp & 8):
            order.append((io[base + 8 + 2 * n] & 3, n))
    for pr in range(3, -1, -1):
        for n in sorted((n for q, n in order if q == pr), reverse=True):
            ctl = u16(io, base + 8 + 2 * n)
            ch, sc, c8 = cbase + (ctl >> 2 & 15) * 0x4000, sbase + (ctl >> 8 & 31) * 0x800, ctl >> 7 & 1
            hx, hy = scroll.get((base, n), (0, 0))
            kind = "text" if n < 2 or mode == 0 or n == 2 and mode in (1, 3) else "ext" if mode in (3, 4, 5) and (n == 3 or mode == 5) else "affine"
            sz = ctl >> 14
            print(f"  BG{n} {kind} prio={pr} char={ch:x} map={sc:x} 8bpp={c8} size={sz} scroll={hx},{hy}")
            for y in range(192):
                for x in range(256):
                    if kind == "text":
                        w, h = (512 if sz & 1 else 256), (512 if sz & 2 else 256)
                        X, Y = (x + hx) % w, (y + hy) % h
                        blk = (X >> 8) + (Y >> 8) * (2 if sz == 3 else 1)
                        e = u16(bg, sc + blk * 0x800 + (Y >> 3 & 31) * 64 + (X >> 3 & 31) * 2)
                    elif kind == "ext" and not c8:
                        w = 128 << sz
                        X, Y = x % w, y % w
                        e, c8x = u16(bg, sc + (Y >> 3) * (w >> 3) * 2 + (X >> 3) * 2), 1
                    elif kind == "ext":
                        bw = (128, 256, 512, 512)[sz]
                        at = (ctl >> 8 & 31) * 0x4000
                        if ctl & 4:
                            c = u16(bg, at + (y * bw + x) * 2)
                            if c >> 15:
                                px[x, y] = rgb(c)
                        else:
                            c = bg[at + y * bw + x] if at + y * bw + x < len(bg) else 0
                            if c:
                                px[x, y] = rgb(u16(p, c * 2))
                        continue
                    else:
                        w = 128 << sz
                        t = bg[sc + (y % w >> 3) * (w >> 3) + (x % w >> 3)]
                        c = bg[ch + t * 64 + (y & 7) * 8 + (x & 7)]
                        if c:
                            px[x, y] = rgb(u16(p, c * 2))
                        continue
                    fx, fy = (7 - (X & 7) if e >> 10 & 1 else X & 7), (7 - (Y & 7) if e >> 11 & 1 else Y & 7)
                    if c8 or kind == "ext":
                        a = ch + (e & 1023) * 64 + fy * 8 + fx
                        c = bg[a] if a < len(bg) else 0
                        if c:
                            slot = n + (2 if n < 2 and ctl >> 13 & 1 else 0)
                            px[x, y] = rgb(u16(ext_bg, slot * 0x2000 + (e >> 12) * 512 + c * 2) if disp >> 30 & 1 else u16(p, c * 2))
                    else:
                        a = ch + (e & 1023) * 32 + fy * 4 + fx // 2
                        c = (bg[a] if a < len(bg) else 0) >> 4 * (fx & 1) & 15
                        if c:
                            px[x, y] = rgb(u16(p, (e >> 12) * 32 + c * 2))
        if disp >> 12 & 1:
            for i in range(127, -1, -1):
                a0, a1, a2 = u16(oa, i * 8), u16(oa, i * 8 + 2), u16(oa, i * 8 + 4)
                if a0 >> 8 & 3 == 2 or a2 >> 10 & 3 != pr or a0 >> 10 & 3 >= 2:
                    continue
                w, h = [[(8, 8), (16, 16), (32, 32), (64, 64)], [(16, 8), (32, 8), (32, 16), (64, 32)], [(8, 16), (8, 32), (16, 32), (32, 64)]][min(a0 >> 14, 2)][a1 >> 14]
                sprites.append(1)
                X0, Y0, c8 = (a1 & 511) - (512 if a1 & 256 else 0), a0 & 255, a0 >> 13 & 1
                Y0 -= 256 if Y0 >= 192 else 0
                step = 32 << (disp >> 20 & 3) if disp >> 4 & 1 else 32
                for y in range(h):
                    for x in range(w):
                        if not (0 <= X0 + x < 256 and 0 <= Y0 + y < 192):
                            continue
                        aff = a0 >> 8 & 1
                        sx, sy = (w - 1 - x if a1 >> 12 & 1 and not aff else x), (h - 1 - y if a1 >> 13 & 1 and not aff else y)
                        row = (w >> 3) * (sy >> 3) if disp >> 4 & 1 else 0
                        if c8:
                            a = (a2 & 1023) * step + ((row + (sx >> 3)) * 64 if disp >> 4 & 1 else (sy >> 3) * 1024 + (sx >> 3) * 64) + (sy & 7) * 8 + (sx & 7)
                            c = obj[a] if a < len(obj) else 0
                            col = u16(ext_obj, (a2 >> 12) * 512 + c * 2) if disp >> 31 else u16(p, 0x200 + c * 2)
                        else:
                            a = (a2 & 1023) * step + ((row + (sx >> 3)) * 32 if disp >> 4 & 1 else (sy >> 3) * 1024 + (sx >> 3) * 32) + (sy & 7) * 4 + (sx & 7) // 2
                            c = (obj[a] if a < len(obj) else 0) >> 4 * (sx & 1) & 15
                            col = u16(p, 0x200 + (a2 >> 12) * 32 + c * 2)
                        if c:
                            px[X0 + x, Y0 + y] = rgb(col)
    return img


scroll = {(b, n): (u16(io, b + 0x10 + 4 * n) & 511, u16(io, b + 0x12 + 4 * n) & 511) for b in (0, 0x1000) for n in range(4)}
out = Image.new("RGB", (256, 392), (40, 40, 40))
for name, args, y in (("top", (0, abg, aobj, pal[:0x400], oam[:0x400], extpal("abg"), extpal("aobj")), 0),
                      ("bottom", (0x1000, bbg, bobj, pal[0x400:], oam[0x400:], extpal("bbg"), extpal("bobj")), 200)):
    sprites = []
    print(name, "DISPCNT", hex(u32(io, args[0])), "brightness", hex(u16(io, args[0] + 0x6C)))
    out.paste(screen(*args), (0, y))
    print("  sprites", len(sprites))
print("POWCNT", hex(u16(io, 0x304)), "VRAMCNT", [hex(v) for v in CNT], "3D commands seen", u32(d, len(d) - 8), "swaps", u32(d, len(d) - 4))
out.resize((512, 784), Image.NEAREST).save(sys.argv[1] if len(sys.argv) > 1 else "build/view.png")
