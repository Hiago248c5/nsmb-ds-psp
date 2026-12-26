"""Read-only parser for a Nintendo DS ROM: header, ARM9/ARM7 binaries, overlays."""
import struct, sys


def u32(b, o):
    return struct.unpack_from("<I", b, o)[0]


def blz_decompress(data):
    """Nintendo backward LZ (compressed ARM9 and overlays)."""
    end_info, extra = struct.unpack_from("<II", data, len(data) - 8)
    if extra == 0:
        return bytes(data)
    header_len, comp_len = end_info >> 24, end_info & 0xFFFFFF
    if not 8 <= header_len <= comp_len <= len(data):
        raise ValueError("bad BLZ footer")
    out = bytearray(data) + bytearray(extra)
    src, dst, stop = len(data) - header_len, len(out), len(data) - comp_len
    while src > stop:
        src -= 1
        flags = out[src]
        for bit in range(7, -1, -1):
            if src <= stop:
                break
            if flags >> bit & 1:
                src -= 2
                pair = out[src + 1] << 8 | out[src]
                for _ in range((pair >> 12) + 3):
                    dst -= 1
                    out[dst] = out[dst + (pair & 0xFFF) + 3]
            else:
                src -= 1
                dst -= 1
                out[dst] = out[src]
    return bytes(out)


class Rom:
    def __init__(self, path):
        with open(path, "rb") as f:
            d = self.data = f.read()
        self.title = d[:12].rstrip(b"\0").decode("ascii")
        self.code = d[12:16].decode("ascii")
        self.revision = d[0x1E]
        self.arm9_off, self.arm9_entry, self.arm9_ram, self.arm9_size = struct.unpack_from("<4I", d, 0x20)
        self.arm7_off, self.arm7_entry, self.arm7_ram, self.arm7_size = struct.unpack_from("<4I", d, 0x30)
        self.fat_off, self.fat_size = struct.unpack_from("<2I", d, 0x48)
        self.ovt9_off, self.ovt9_size, self.ovt7_off, self.ovt7_size = struct.unpack_from("<4I", d, 0x50)

    def file(self, i):
        a, b = struct.unpack_from("<2I", self.data, self.fat_off + i * 8)
        return self.data[a:b]

    def arm9_raw(self):
        return self.data[self.arm9_off:self.arm9_off + self.arm9_size]

    def arm7(self):
        return self.data[self.arm7_off:self.arm7_off + self.arm7_size]

    def overlays9(self):
        for o in range(self.ovt9_off, self.ovt9_off + self.ovt9_size, 32):
            i, ram, size, bss, si, se, fid, fl = struct.unpack_from("<8I", self.data, o)
            raw = self.file(fid)
            yield dict(id=i, ram=ram, size=size, bss=bss, init=(si, se),
                       data=blz_decompress(raw[:fl & 0xFFFFFF]) if fl >> 24 & 1 else raw)


if __name__ == "__main__":
    r = Rom(sys.argv[1])
    print(r.title, r.code, "rev", r.revision)
    print(f"arm9 ram={r.arm9_ram:#x} entry={r.arm9_entry:#x} size={r.arm9_size:#x}")
    print(f"arm7 ram={r.arm7_ram:#x} entry={r.arm7_entry:#x} size={r.arm7_size:#x}")
    ovs = list(r.overlays9())
    bad = [o["id"] for o in ovs if len(o["data"]) != o["size"]]
    print(f"overlays9={len(ovs)} total={sum(o['size'] for o in ovs):#x} size mismatches={bad}")
    for o in ovs[:12]:
        print(f"  {o['id']:3} ram={o['ram']:#x} size={o['size']:#x} bss={o['bss']:#x}")
    a9 = r.arm9_raw()
    for i in range(0, len(a9) - 8, 4):
        if u32(a9, i) == 0xDEC00621 and u32(a9, i + 4) == 0x2106C0DE:
            p = i - 0x1C
            print(f"module params @ {r.arm9_ram + p:#x}:", [hex(u32(a9, p + k * 4)) for k in range(7)])
