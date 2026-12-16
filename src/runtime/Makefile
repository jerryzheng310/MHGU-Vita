# PSV runtime bootstrap — out-of-tree VitaSDK build.
#
# NOTE FOR LINTERS: this is a GNU Makefile, not a shell script.  The `:=`
# assignments and `$(VAR)` recipe expansions below are make syntax; the shell
# only ever sees the fully expanded recipe line.  The directives on the next
# line only matter for generic linters that parse this file as /bin/sh.
# shellcheck disable=SC2276,SC2068,SC2086,SC2046,SC1097
#
# Nothing is written next to the sources and no existing probe/demo product is
# touched: every object, ELF, SELF, SFO and VPK lands under $(OUT).
#
# Usage (from the repo root):
#   make -C src/runtime OUT=$PWD/build/psv-runtime/runtime-v1
#
# Requires the project-local ARM target-header overlay: the VitaSDK install lost
# its own newlib system headers (arm-vita-eabi/include/sys is empty).  README.md
# ("Toolchain") records where the overlay comes from and how to re-create it.
# The global SDK is never modified by this makefile.

VITASDK ?= /usr/local/vitasdk

CC            := $(VITASDK)/bin/arm-vita-eabi-gcc
VITA_ELF      := $(VITASDK)/bin/vita-elf-create
VITA_FSELF    := $(VITASDK)/bin/vita-make-fself
VITA_SFO      := $(VITASDK)/bin/vita-mksfoex
VITA_VPK      := $(VITASDK)/bin/vita-pack-vpk

ROOT          := $(abspath ../..)
SRC_DIR       := $(abspath .)
APP_DIR       := $(abspath ../app)
COMPAT_DIR    := $(abspath ../compat/3ds)
PLATFORM_DIR  := $(abspath ../platform/vita)
OUT           ?= $(ROOT)/build/psv-runtime/runtime-v1
OVERLAY       ?= $(ROOT)/build/vita-local-deps/vita-newlib-headers-0da3cb1dbdb8

TITLE_ID      := MHXXPORT1
TITLE_NAME    := MHXX PSV Runtime Bootstrap
VPK           := $(OUT)/mhxx-runtime.vpk

# Fixed timestamp so param.sfo/eboot.bin (and therefore the VPK entry mtimes)
# do not depend on when the tree was checked out.  This makes the recipe
# *time-stable*; it is NOT a claim that two builds are byte identical.
SOURCE_DATE_EPOCH ?= 1700000000

HDRS := runtime.h sha256.h guest_map.h guest_layout.h asset_io.h guest_image.h log.h \
        backend.h backend_entry.h backend_entry_internal.h backend_entry_startup_internal.h \
        memory_query.h process_info.h \
        runtime_run.h runtime_memory.h asset_read.h log_file.h \
        state_json.h
COMPAT_HDRS := kernel_objects.h srv_endpoint.h

PORTABLE_SRCS := sha256.c log.c status.c guest_map.c guest_layout.c guest_image.c \
                 backend_null.c backend_entry.c backend_entry_init.c \
                 backend_entry_transfer.c backend_entry_svc.c backend_entry_wrapper.c \
                 backend_entry_caller.c backend_entry_tls.c \
                 backend_entry_startup.c backend_entry_startup_isa.c \
                 backend_entry_startup_excl.c backend_entry_startup_sysreg.c \
                 backend_entry_memory_query.c \
                 backend_entry_process_info.c \
                 backend_entry_srv_connect.c backend_entry_srv_ipc.c \
                 memory_query.c \
                 process_info.c \
                 runtime_run.c runtime_memory.c asset_read.c log_file.c state_json.c
TARGET_SRCS   := vita_io.c vita_main.c

OBJS := $(addprefix $(OUT)/obj/,$(PORTABLE_SRCS:.c=.o)) \
        $(OUT)/obj/hle_bridge.o \
        $(OUT)/obj/kernel_objects.o \
        $(OUT)/obj/srv_endpoint.o \
        $(OUT)/obj/vita_io.o \
        $(OUT)/obj/vita_main.o

# -isystem places the restored newlib target headers after the SDK's own include
# dirs but before the compiler's built-in ones, which is exactly where the real
# SDK would have installed them.
CFLAGS := -std=c11 -O2 -marm -mcpu=cortex-a9 -fno-ident \
          -ffile-prefix-map=$(ROOT)=. \
          -I$(SRC_DIR) -I$(PLATFORM_DIR) -I$(COMPAT_DIR) -I$(APP_DIR) \
          -Wall -Wextra -Werror -isystem $(OVERLAY)
LDFLAGS := -Wl,-q -Wl,--gc-sections
LIBS := -lSceProcessmgr_stub -lSceIofilemgr_stub

# Source fingerprint recorded inside the binary and the state report.
# Covers all production C/H sources across app/runtime/compat/platform + the recipe itself.
# Computed by the shared Python source-identity module; fails closed on non-zero exit
# or empty output (a missing directory, source file, or the recipe itself).
PYTHON ?= python3
SOURCE_SHA := $(shell $(PYTHON) "$(ROOT)/tools/vita/check_artifacts.py" --source-sha "$(ROOT)")
SOURCE_SHA_STATUS := $(.SHELLSTATUS)
$(if $(filter-out 0,$(SOURCE_SHA_STATUS)),$(error source-sha script exited with status $(SOURCE_SHA_STATUS)))
$(if $(strip $(SOURCE_SHA)),$(info source-sha ok),$(error source-sha produced empty output))
CC_VERSION := $(shell $(CC) --version 2>/dev/null | head -1)
# Hashes that identify the recipe and the header overlay actually used.
RECIPE_SHA := $(shell sha256sum $(SRC_DIR)/Makefile | cut -d' ' -f1)
OVERLAY_MANIFEST_SHA := $(shell sha256sum $(OVERLAY)/MANIFEST.sha256 2>/dev/null | cut -d' ' -f1)
DEFINES := -DGR_BUILD_SOURCE_SHA='"$(SOURCE_SHA)"' -DGR_BUILD_CC_VERSION='"$(CC_VERSION)"'

export LC_ALL := C
export TZ := UTC

.PHONY: all elf vpk verify print-config force

all: vpk

print-config:
	@echo "ROOT=$(ROOT)"
	@echo "SRC_DIR=$(SRC_DIR)"
	@echo "OUT=$(OUT)"
	@echo "OVERLAY=$(OVERLAY)"
	@echo "CC=$(CC)"
	@echo "CC_VERSION=$(CC_VERSION)"
	@echo "SOURCE_SHA=$(SOURCE_SHA)"
	@echo "TITLE_ID=$(TITLE_ID)"
	@echo "SOURCE_DATE_EPOCH=$(SOURCE_DATE_EPOCH)"

$(OUT):
	@mkdir -p $(OUT)

${OUT}/obj: | ${OUT}
	@mkdir -p ${OUT}/obj

${OUT}/obj/%.o: $(SRC_DIR)/%.c $(addprefix $(SRC_DIR)/,${HDRS}) $(addprefix $(COMPAT_DIR)/,${COMPAT_HDRS}) | ${OUT}/obj
	${CC} ${CFLAGS} ${DEFINES} -c $< -o $@

${OUT}/obj/hle_bridge.o: $(COMPAT_DIR)/hle_bridge.c $(addprefix $(SRC_DIR)/,${HDRS}) $(addprefix $(COMPAT_DIR)/,${COMPAT_HDRS}) | ${OUT}/obj
	${CC} ${CFLAGS} ${DEFINES} -c $< -o $@

${OUT}/obj/kernel_objects.o: $(COMPAT_DIR)/kernel_objects.c $(addprefix $(SRC_DIR)/,${HDRS}) $(addprefix $(COMPAT_DIR)/,${COMPAT_HDRS}) | ${OUT}/obj
	${CC} ${CFLAGS} ${DEFINES} -c $< -o $@

# The compat service endpoint + owned PID realm: a src/compat/3ds source, built with
# the same rule shape as kernel_objects.o (same header dependency sets).
${OUT}/obj/srv_endpoint.o: $(COMPAT_DIR)/srv_endpoint.c $(addprefix $(SRC_DIR)/,${HDRS}) $(addprefix $(COMPAT_DIR)/,${COMPAT_HDRS}) | ${OUT}/obj
	${CC} ${CFLAGS} ${DEFINES} -c $< -o $@

${OUT}/obj/vita_io.o: $(PLATFORM_DIR)/vita_io.c $(addprefix $(SRC_DIR)/,${HDRS}) $(PLATFORM_DIR)/vita_io.h | ${OUT}/obj
	${CC} ${CFLAGS} ${DEFINES} -c $< -o $@

${OUT}/obj/vita_main.o: $(APP_DIR)/vita_main.c $(addprefix $(SRC_DIR)/,${HDRS}) $(PLATFORM_DIR)/vita_io.h | ${OUT}/obj
	${CC} ${CFLAGS} ${DEFINES} -c $< -o $@

${OUT}/mhxx-runtime.elf: ${OBJS}
	${CC} ${CFLAGS} ${LDFLAGS} -o $@ ${OBJS} ${LIBS}

${OUT}/mhxx-runtime.velf: ${OUT}/mhxx-runtime.elf
	${VITA_ELF} $< $@

${OUT}/eboot.bin: ${OUT}/mhxx-runtime.velf
	${VITA_FSELF} $< $@

# vita-mksfoex exits 0 even when it cannot create the output file, so its exit
# status proves nothing: the non-empty check below is the real gate.
# Always regenerated: a stale param.sfo from an earlier run in the same
# directory must never be re-packed into a new VPK.
force:

${OUT}/param.sfo: force | ${OUT}
	${VITA_SFO} -s TITLE_ID=${TITLE_ID} -d ATTRIBUTE2=12 "${TITLE_NAME}" $@
	@test -s ${OUT}/param.sfo || { echo 'error: param.sfo is empty (vita-mksfoex failed silently)' >&2; rm -f ${OUT}/param.sfo; exit 1; }

# Normalise the packed entries' mtimes before zipping so the archive metadata is
# reproducible from the recipe alone.  Both inputs are re-checked here so a
# missing/empty artifact can never be packed into a plausible-looking VPK.
# Build identity: ties an artifact to the exact recipe, header overlay and
# toolchain that produced it, without baking absolute paths into the ELF.
${OUT}/build-identity.txt: force | ${OUT}
	@: > ${OUT}/build-identity.txt
	@echo 'title_id=${TITLE_ID}' >> ${OUT}/build-identity.txt
	@echo 'source_sha=${SOURCE_SHA}' >> ${OUT}/build-identity.txt
	@echo 'recipe_sha=$(RECIPE_SHA)' >> ${OUT}/build-identity.txt
	@echo 'overlay_manifest_sha=$(OVERLAY_MANIFEST_SHA)' >> ${OUT}/build-identity.txt
	@echo 'cc_version=${CC_VERSION}' >> ${OUT}/build-identity.txt
	@echo 'cflags=${CFLAGS}' >> ${OUT}/build-identity.txt
	@echo 'source_date_epoch=${SOURCE_DATE_EPOCH}' >> ${OUT}/build-identity.txt

${VPK}: ${OUT}/param.sfo ${OUT}/eboot.bin ${OUT}/build-identity.txt
	@test -s ${OUT}/param.sfo || { echo "error: empty param.sfo" >&2; exit 1; }
	@test -s ${OUT}/eboot.bin || { echo "error: empty eboot.bin" >&2; exit 1; }
	touch -d @${SOURCE_DATE_EPOCH} ${OUT}/eboot.bin ${OUT}/param.sfo
	${VITA_VPK} -s ${OUT}/param.sfo -b ${OUT}/eboot.bin $@
	@test -s ${VPK} || { echo 'error: empty VPK' >&2; exit 1; }

elf: ${OUT}/mhxx-runtime.elf
vpk: ${VPK}

verify: ${VPK}
	@echo "== artifacts under ${OUT} =="
	@ls -l ${OUT}/mhxx-runtime.elf ${OUT}/mhxx-runtime.velf ${OUT}/eboot.bin \
	        ${OUT}/param.sfo ${VPK}
	@echo "== sha256 =="
	@sha256sum ${OUT}/mhxx-runtime.elf ${OUT}/mhxx-runtime.velf ${OUT}/eboot.bin \
	           ${OUT}/param.sfo ${VPK}
	@echo "== ELF machine =="
	@${VITASDK}/bin/arm-vita-eabi-readelf -h ${OUT}/mhxx-runtime.elf | grep -E 'Machine|Class|Flags'
