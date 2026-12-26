"""Write patch.txt so that level 1-1 opens another level file: level.py rom.nds H08_2 [folder]   (no name: list them)"""
import struct, sys
d = open(sys.argv[1], "rb").read()
fnt, _, fat, _ = struct.unpack_from("<4I", d, 0x40)
files = {}
def walk(i, path):
    off, first, _ = struct.unpack_from("<IHH", d, fnt + (i & 0xFFF) * 8); p = fnt + off
    while d[p]:
        n = d[p] & 127; s = d[p + 1:p + 1 + n].decode("latin1")
        if d[p] & 128: walk(struct.unpack_from("<H", d, p + 1 + n)[0], path + s + "/"); p += 3 + n
        else: files[path + s] = first; first += 1; p += 1 + n
walk(0xF000, "")
levels = sorted(k[7:-4] for k in files if k.startswith("course/") and k[7].isupper() and k[10:11] == "_" and not k.endswith("bgdat.bin"))
if len(sys.argv) < 3: print(*levels); sys.exit()
with open((sys.argv[3] if len(sys.argv) > 3 else ".") + "/patch.txt", "w") as f:
    for end in (".bin", "_bgdat.bin"):
        src, dst = files["course/A01_1" + end], files["course/" + sys.argv[2] + end]
        for k in (0, 4): f.write("%x %x\n" % (fat + src * 8 + k, struct.unpack_from("<I", d, fat + dst * 8 + k)[0]))
