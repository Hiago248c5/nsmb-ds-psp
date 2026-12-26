"""Share of pixels that clearly differ between folder/build (PSP) and folder/pc/build, per picture."""
import glob, os, struct, sys
def pixels(f): return open(f, "rb").read()[54:]
out = []
for f in sorted(glob.glob(sys.argv[1] + "/pc/build/shot*.bmp")):
    g = sys.argv[1] + "/build/" + os.path.basename(f); n = os.path.basename(f)[5:9]
    if not os.path.exists(g): out.append(n + ":missing"); continue
    a, b = pixels(f), pixels(g)
    bad = sum(1 for i in range(0, len(a), 4) if abs(a[i] - b[i]) > 40 or abs(a[i + 1] - b[i + 1]) > 40 or abs(a[i + 2] - b[i + 2]) > 40)
    out.append("%s:%.1f%%" % (n, 400 * bad / len(a)))
print(*out)
