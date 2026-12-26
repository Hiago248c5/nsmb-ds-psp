"""Disassemble converted-module code: dis.py rom module start end"""
import os, subprocess, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from analyze import load_modules
from ndsrom import Rom
m = next(x for x in load_modules(Rom(sys.argv[1])) if x.name == sys.argv[2])
a, b = int(sys.argv[3], 16), int(sys.argv[4], 16)
open("build/dis.bin", "wb").write(m.data[a - m.base:b - m.base])
out = subprocess.run([r"C:\devkitPro\devkitARM\bin\arm-none-eabi-objdump.exe", "-D", "-b", "binary", "-marm", "-Mreg-names-std",
                      f"--adjust-vma={a:#x}", "build/dis.bin"], capture_output=True, text=True).stdout
print("\n".join("\t".join(l.split("\t")[i] for i in (0, 1, 2, 3) if i < len(l.split("\t"))) for l in out.splitlines()[7:]))
