#!/bin/sh
# Compare the fast 2D painter with the simple one on a real run: sh tests/test_ppu.sh rom.nds frames "input script" [work folder]
set -e
export PATH="$PWD/toolchain/w64devkit/bin:$PATH"
[ build/test_ppu.exe -nt build/nsmb.exe ] 2>/dev/null && [ build/test_ppu.exe -nt tests/ppu_reference.c ] || {
gcc -O2 -w -fwrapv -Iruntime -c tests/ppu_reference.c -o build/ppu_reference.o
gcc build/obj/*.o build/ppu_reference.o -Wl,--stack,67108864 -Wl,--wrap=ppu_line,--wrap=ppu_map,--wrap=ppu_ref_written -lgdi32 -lwinmm -o build/test_ppu.exe; }
top=$PWD; mkdir -p "${4:-build/t/p}/build"; cd "${4:-build/t/p}"
"$top/build/test_ppu.exe" "$1" "$2" "$3" > ppu.txt
grep DIFFERENT ppu.txt | head -12; grep COMPARED ppu.txt | tail -1
