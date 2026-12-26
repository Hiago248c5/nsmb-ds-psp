#!/bin/sh
# Build the level tester: both 2D painters compared, state saving, feature report.
export PATH="$PWD/toolchain/w64devkit/bin:$PATH"; set -e
make -j2 >/dev/null
gcc -O2 -w -fwrapv -Iruntime -c tests/ppu_reference.c -o build/ppu_reference.o
gcc -O2 -w -Iruntime -DFIRST -c tests/state.c -o build/state0.o; gcc -O2 -w -Iruntime -c tests/state.c -o build/state1.o
rt=$(ls build/obj/rt_*.o); gen=$(ls build/obj/*.o | grep -v 'obj.rt_')
gcc build/state0.o $rt build/ppu_reference.o build/state1.o $gen -Wl,--stack,67108864 -Wl,--disable-dynamicbase -Wl,--wrap=ppu_line,--wrap=ppu_map,--wrap=ppu_ref_written,--wrap=input_frame,--wrap=arm9_0200696c -lgdi32 -lwinmm -o build/levels.exe
nm build/levels.exe | grep -E " state_|main_ram| dtcm$| cpu$| rom_file| screen$" | sort
# The state only fits this very program, so it is made again each time. $1 = rom
mkdir -p build/lv/x/build; T="$(cygpath -m "$PWD")"; echo 3300 > build/lv/x/skip.txt
(cd build/lv/x; STATE_SAVE="2900 $T/build/map.state" "$T/build/levels.exe" "$1" 3800 "300:A 306:- 600:A 606:- 2800:RIGHT 2810:-" | grep "state saved")
