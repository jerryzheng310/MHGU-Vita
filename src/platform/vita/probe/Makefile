# P1C PSV platform probe. Requires VITASDK (default /usr/local/vitasdk).
VITASDK ?= /usr/local/vitasdk
CC       := $(VITASDK)/bin/arm-vita-eabi-gcc
VITA_ELF := $(VITASDK)/bin/vita-elf-create
VITA_FSELF := $(VITASDK)/bin/vita-make-fself
VITA_SFO := $(VITASDK)/bin/vita-mksfoex
VITA_VPK := $(VITASDK)/bin/vita-pack-vpk

CFLAGS  := -O2 -Wall -Wextra -Werror -std=c11 -I.
LDFLAGS := -Wl,-q -Wl,--gc-sections
LIBS    := -lvita2d -lSceGxm_stub -lSceDisplay_stub -lSceCtrl_stub \
           -lSceProcessmgr_stub -lSceSysmem_stub -lSceIofilemgr_stub \
           -lSceAppMgr_stub -lSceCommonDialog_stub -lScePgf_stub -lm

OBJS := main.o probe_arm.o probe_thumb.o

all: probe.vpk

main.o: main.c probe_abi.h
	$(CC) $(CFLAGS) -c main.c -o $@

probe_arm.o: probe_arm.c probe_abi.h
	$(CC) $(CFLAGS) -marm -c probe_arm.c -o $@

probe_thumb.o: probe_thumb.c probe_abi.h
	$(CC) $(CFLAGS) -mthumb -c probe_thumb.c -o $@

probe.elf: $(OBJS)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(OBJS) $(LIBS)

probe.velf: probe.elf
	$(VITA_ELF) $< $@

eboot.bin: probe.velf
	$(VITA_FSELF) $< $@

param.sfo:
	$(VITA_SFO) -s TITLE_ID=MHGUPROB1 -d ATTRIBUTE2=12 "MHGU PSV Probe" $@

probe.vpk: param.sfo eboot.bin
	$(VITA_VPK) -s param.sfo -b eboot.bin $@

clean:
	rm -f $(OBJS) probe.elf probe.velf eboot.bin param.sfo probe.vpk

.PHONY: all clean
