# make -j2 : builds build/nsmb.exe from the generated code in build/gen
CC = gcc
CFLAGS = -O1 -w -fwrapv -fno-strict-aliasing -Iruntime -Ibuild/gen
GEN = $(patsubst build/gen/%.c,build/obj/%.o,$(wildcard build/gen/*.c))
RT = $(patsubst runtime/%.c,build/obj/rt_%.o,$(wildcard runtime/*.c))
build/nsmb.exe: $(GEN) $(RT)
	$(CC) $^ -Wl,--stack,67108864 -lgdi32 -lwinmm -o $@
gen: $(GEN)
build/obj/%.o: build/gen/%.c runtime/cpu.h
	$(CC) $(CFLAGS) -c $< -o $@
build/obj/rt_%.o: runtime/%.c runtime/cpu.h runtime/dispatch.h runtime/nds.h
	$(CC) -O2 -Wall -fwrapv -fno-strict-aliasing -Iruntime -c $< -o $@
