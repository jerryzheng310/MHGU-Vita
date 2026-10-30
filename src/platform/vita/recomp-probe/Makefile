# Independent headless diagnostic; no UIDemo/GXM, installation, or remote target.
VITASDK ?= /usr/local/vitasdk
PYTHON ?= python3
ROOT := $(abspath ../../../..)
OUT := $(ROOT)/build/recomp-probe
CC := $(VITASDK)/bin/arm-vita-eabi-gcc
CFLAGS := -O2 -fno-lto -marm -Wall -Wextra -Werror -std=c11 -I. -I$(OUT)
LDFLAGS := -fno-lto -Wl,-q -Wl,--gc-sections
OBJS := $(OUT)/vita-main.o $(OUT)/vita-fixtures.o $(OUT)/vita-adapter.o $(OUT)/vita-leaf.o $(OUT)/vita-oracle.o

.PHONY: all generate
all: generate
	$(MAKE) $(OUT)/recomp-probe.vpk

# Always reverify original/upstream hashes; generation never trusts timestamps.
generate:
	cd $(ROOT) && $(PYTHON) -B tools/mhxx/recomp_leaf.py test

$(OUT)/vita-main.o: main.c leaf_adapter.h
	$(CC) $(CFLAGS) -c "$<" -o "$@"
$(OUT)/vita-fixtures.o: fixtures.c leaf_adapter.h
	$(CC) $(CFLAGS) -c "$<" -o "$@"
$(OUT)/vita-adapter.o: leaf_adapter.c leaf_adapter.h
	$(CC) $(CFLAGS) -c "$<" -o "$@"
$(OUT)/vita-leaf.o: $(OUT)/leaf_generated.c leaf_adapter.h
	$(CC) $(CFLAGS) -c "$<" -o "$@"
$(OUT)/vita-oracle.o: $(OUT)/oracle_expected.c
	$(CC) $(CFLAGS) -c "$<" -o "$@"
$(OUT)/recomp-probe.elf: $(OBJS)
	$(CC) $(CFLAGS) $(LDFLAGS) -o "$@" $(OBJS) -lSceProcessmgr_stub -lSceIofilemgr_stub
$(OUT)/recomp-probe.velf: $(OUT)/recomp-probe.elf
	$(VITASDK)/bin/vita-elf-create "$<" "$@"
$(OUT)/eboot.bin: $(OUT)/recomp-probe.velf
	$(VITASDK)/bin/vita-make-fself "$<" "$@"
$(OUT)/param.sfo:
	$(VITASDK)/bin/vita-mksfoex -s TITLE_ID=MHGURCMP1 -d ATTRIBUTE2=12 "MHXX Recomp Leaf Probe" "$@"
$(OUT)/recomp-probe.vpk: $(OUT)/param.sfo $(OUT)/eboot.bin
	$(VITASDK)/bin/vita-pack-vpk -s $(OUT)/param.sfo -b $(OUT)/eboot.bin "$@"
