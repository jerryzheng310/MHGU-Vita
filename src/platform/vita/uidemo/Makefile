# P1D PSV single-screen demo (real pad -> hunter_input -> single_screen).
VITASDK ?= /usr/local/vitasdk
CC       := $(VITASDK)/bin/arm-vita-eabi-gcc
VITA_ELF := $(VITASDK)/bin/vita-elf-create
VITA_FSELF := $(VITASDK)/bin/vita-make-fself
VITA_SFO := $(VITASDK)/bin/vita-mksfoex
VITA_VPK := $(VITASDK)/bin/vita-pack-vpk

CFLAGS  := -O2 -Wall -Wextra -Werror -std=c11 -I../../../input -I../../../ui
LDFLAGS := -Wl,-q -Wl,--gc-sections
LIBS    := -lvita2d -lSceGxm_stub -lSceDisplay_stub -lSceCtrl_stub \
           -lSceProcessmgr_stub -lSceSysmem_stub -lSceIofilemgr_stub \
           -lSceAppMgr_stub -lSceCommonDialog_stub -lScePgf_stub -lm

OBJS := main.o hunter_input.o single_screen.o

all: uidemo.vpk

main.o: main.c ../../../input/hunter_input.h ../../../ui/single_screen.h
	$(CC) $(CFLAGS) -c main.c -o $@

hunter_input.o: ../../../input/hunter_input.c ../../../input/hunter_input.h
	$(CC) $(CFLAGS) -c ../../../input/hunter_input.c -o $@

single_screen.o: ../../../ui/single_screen.c ../../../ui/single_screen.h ../../../input/hunter_input.h
	$(CC) $(CFLAGS) -c ../../../ui/single_screen.c -o $@

uidemo.elf: $(OBJS)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(OBJS) $(LIBS)

uidemo.velf: uidemo.elf
	$(VITA_ELF) $< $@

eboot.bin: uidemo.velf
	$(VITA_FSELF) $< $@

param.sfo:
	$(VITA_SFO) -s TITLE_ID=MHGUIDEM1 -d ATTRIBUTE2=12 "MHGU PSV Single Screen" $@

uidemo.vpk: param.sfo eboot.bin
	$(VITA_VPK) -s param.sfo -b eboot.bin $@

clean:
	rm -f $(OBJS) uidemo.elf uidemo.velf eboot.bin param.sfo uidemo.vpk

.PHONY: all clean
