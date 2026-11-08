# NOTE FOR LINTERS: this is a GNU Makefile, not a shell script; `$(if ...)` below is make syntax.
# shellcheck disable=SC1073,SC1050,SC1072,SC2086
#
# MHGU memory-budget probe — standalone Vita app, out-of-tree build.
#
# It is deliberately independent of the game archive and of the resource package: the point of this
# binary is to measure what the kernel gives this application on real hardware, without any of the
# port's machinery in the way.  Nothing is written next to the sources.
#
# Usage (from the repo root):
#   make -C src/platform/vita/memprobe OUT=$PWD/build/memprobe/probe-v1
#   make -C src/platform/vita/memprobe OUT=$PWD/build/memprobe/probe-v1 verify

VITASDK ?= /usr/local/vitasdk

CC          := $(VITASDK)/bin/arm-vita-eabi-gcc
VITA_ELF    := $(VITASDK)/bin/vita-elf-create
VITA_FSELF  := $(VITASDK)/bin/vita-make-fself
VITA_SFO    := $(VITASDK)/bin/vita-mksfoex
VITA_VPK    := $(VITASDK)/bin/vita-pack-vpk

ROOT        := $(abspath ../../../..)
SRC_DIR     := $(abspath .)
OUT         ?= $(ROOT)/build/memprobe/probe-v1
OVERLAY     ?= $(ROOT)/build/vita-local-deps/vita-newlib-headers-0da3cb1dbdb8

TITLE_ID    := MHGU00045
TITLE_NAME  := MHGU Mem Probe
VPK         := $(OUT)/mhgu-memprobe.vpk

SOURCE_DATE_EPOCH ?= 1700000000

# The SDK install lost its newlib system headers (arm-vita-eabi/include/sys is empty), so the project-local
# overlay supplies them; the guard keeps a missing overlay from silently producing a header-less build.
OVERLAY_FLAG := $(if $(wildcard $(OVERLAY)/sys/features.h),-isystem $(OVERLAY),)
$(if $(OVERLAY_FLAG),,$(warning newlib overlay not found at $(OVERLAY)/sys: build will likely fail))

PLATFORM_DIR := $(abspath ..)

CFLAGS  := -std=c11 -O2 -marm -mcpu=cortex-a9 -fno-ident -ffile-prefix-map=$(ROOT)=. \
           -I$(PLATFORM_DIR) -Wall -Wextra -Werror $(OVERLAY_FLAG)
LDFLAGS := -Wl,-q
LIBS    := -lSceIofilemgr_stub -lSceProcessmgr_stub -lSceDisplay_stub -lSceCtrl_stub -lSceNotificationUtil_stub -lSceSysmodule_stub

export LC_ALL := C
export TZ := UTC

.PHONY: all vpk verify force print-config

all: vpk

print-config:
	@echo "CC=$(CC)"
	@echo "OUT=$(OUT)"
	@echo "OVERLAY_FLAG=$(OVERLAY_FLAG)"
	@echo "TITLE_ID=$(TITLE_ID)"

$(OUT):
	@mkdir -p $(OUT)

$(OUT)/main.o: $(SRC_DIR)/main.c $(PLATFORM_DIR)/res_screen.h | $(OUT)
	$(CC) $(CFLAGS) -c $< -o $@

# The shared on-screen text path lives next to the port's other platform code; the probe builds it from
# source instead of linking anything out of the game archive.
$(OUT)/res_screen.o: $(PLATFORM_DIR)/res_screen.c $(PLATFORM_DIR)/res_screen.h \
                     $(PLATFORM_DIR)/res_screen_image.h $(PLATFORM_DIR)/res_screen_font.h | $(OUT)
	$(CC) $(CFLAGS) -c $< -o $@

$(OUT)/mhgu-memprobe.elf: $(OUT)/main.o $(OUT)/res_screen.o
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $^ $(LIBS)

$(OUT)/mhgu-memprobe.velf: $(OUT)/mhgu-memprobe.elf
	$(VITA_ELF) $< $@

$(OUT)/eboot.bin: $(OUT)/mhgu-memprobe.velf
	$(VITA_FSELF) $< $@

force:

$(OUT)/param.sfo: force | $(OUT)
	$(VITA_SFO) -s TITLE_ID=$(TITLE_ID) -d ATTRIBUTE2=12 "$(TITLE_NAME)" $@
	@test -s $(OUT)/param.sfo || { echo 'error: param.sfo is empty (vita-mksfoex failed silently)' >&2; rm -f $(OUT)/param.sfo; exit 1; }

$(VPK): $(OUT)/param.sfo $(OUT)/eboot.bin
	@test -s $(OUT)/param.sfo || { echo 'error: empty param.sfo' >&2; exit 1; }
	@test -s $(OUT)/eboot.bin || { echo 'error: empty eboot.bin' >&2; exit 1; }
	touch -d @$(SOURCE_DATE_EPOCH) $(OUT)/eboot.bin $(OUT)/param.sfo
	$(VITA_VPK) -s $(OUT)/param.sfo -b $(OUT)/eboot.bin $@
	@test -s $(VPK) || { echo 'error: empty VPK' >&2; exit 1; }

vpk: $(VPK)

verify: $(VPK)
	@ls -l $(OUT)/mhgu-memprobe.elf $(OUT)/mhgu-memprobe.velf $(OUT)/eboot.bin $(OUT)/param.sfo $(VPK)
	@sha256sum $(OUT)/eboot.bin $(VPK)
	@$(VITASDK)/bin/arm-vita-eabi-readelf -h $(OUT)/mhgu-memprobe.elf | grep -E 'Machine|Class'
	@$(VITA_VPK) -l $(VPK) 2>/dev/null | head -5 || true
