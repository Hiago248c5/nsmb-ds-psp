# From the project folder: wsl -d psp -u root -- sh psp/build.sh
GEN = $(patsubst build/gen/%.c,build/psp/%.o,$(wildcard build/gen/*.c))
CFLAGS = -Os -G0 -w -fwrapv -fno-strict-aliasing -D_PSP_FW_VERSION=600 -I/opt/pspdev/psp/sdk/include
gen: $(GEN)
# the code that is always loaded runs all the time: speed; levels and minigames: size
$(filter build/psp/arm9_% build/psp/auto%,$(GEN)): CFLAGS += -O2 -DINLINE_MEM
build/psp/%.o: build/gen/%.c runtime/cpu.h
	psp-gcc $(CFLAGS) -Iruntime -Ibuild/gen -c $< -o $@
RT = $(patsubst runtime/%.c,build/psp/rt_%.o,$(filter-out runtime/win.c,$(wildcard runtime/*.c))) build/psp/rt_psp.o
SDK = /opt/pspdev/psp/sdk/lib
OUT ?= out/PSP/GAME/NSMB
all: $(OUT)/EBOOT.PBP
build/psp/rt_%.o: runtime/%.c runtime/cpu.h runtime/dispatch.h runtime/nds.h psp/ge.c
	psp-gcc -O2 -G0 -Wall -Wno-format -fwrapv -fno-strict-aliasing -D_PSP_FW_VERSION=600 -I/opt/pspdev/psp/sdk/include -Iruntime -c $< -o $@
build/psp/rt_psp.o: psp/psp.c runtime/nds.h
	psp-gcc -O2 -G0 -Wall -Wno-format -fwrapv -fno-strict-aliasing -D_PSP_FW_VERSION=600 -I/opt/pspdev/psp/sdk/include -Iruntime -c $< -o $@
build/psp/nsmb.elf: $(GEN) $(RT)
	psp-gcc -L$(SDK) -specs=$(SDK)/prxspecs -Wl,-q,-T$(SDK)/linkfile.prx -Wl,-zmax-page-size=128 $^ $(SDK)/prxexports.o -lpspgu -lpspge -lpspdisplay -lpspctrl -lpspaudio -lpsppower -lpspfpu -lm -o $@
	psp-fixup-imports $@
	psp-size $@
$(OUT)/EBOOT.PBP: build/psp/nsmb.elf
	mkdir -p $(OUT)
	psp-prxgen $< build/psp/nsmb.prx
	mksfoex -d MEMSIZE=1 'NSMB' build/psp/PARAM.SFO
	pack-pbp $@ build/psp/PARAM.SFO NULL NULL NULL NULL NULL build/psp/nsmb.prx NULL
