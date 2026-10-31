# Portable unit tests for the runtime core — HOST build, never cross compiled.
#
# NOTE FOR LINTERS: this is a GNU Makefile, not a shell script.  `:=`
# assignments and `$(fn ...)` calls are make syntax; the shell only ever sees
# fully expanded recipe lines.  Directives below are for linters that insist on
# parsing this file as /bin/sh.
# shellcheck disable=SC2276,SC2068,SC2086,SC2046,SC2091,SC2317
#
# This recipe deliberately keeps the target and host header universes apart:
#   * the guest-side compiler gets the ARM newlib overlay (../Makefile),
#   * this host build gets the project's isolated glibc headers via CPATH.
# Never run both in one environment; a leaked CPATH into the ARM compile is
# exactly the contamination that produces "gnu/stubs-32.h not found".
#
# Usage (from the repo root):
#   make -C src/platform/vita/runtime/hosttest OUT=$PWD/build/psv-runtime/hosttest-v1

RUNTIME_DIR := $(abspath ..)
ROOT := $(abspath ../../../../..)
OUT ?= $(ROOT)/build/psv-runtime/hosttest-v1
CC ?= gcc

# Isolated glibc headers: the host's own /usr/include/sys is empty on this box.
GLIBC_HEADERS ?= $(ROOT)/build/verification-deps/ndm-suspend-six-v1/glibc-headers/usr/include

CFLAGS := -std=c11 -O2 -Wall -Wextra -Werror -I$(RUNTIME_DIR)

PORTABLE_SRCS := sha256.c log.c status.c guest_map.c guest_layout.c guest_image.c \
                 backend_null.c backend_entry.c hle_bridge.c runtime_run.c \
                 asset_read.c log_file.c
PORTABLE_OBJS := $(addprefix $(OUT)/,$(PORTABLE_SRCS:.c=.o))
OBJS := $(PORTABLE_OBJS) $(OUT)/host_test.o
BIN := $(OUT)/host_test
REPRO_BIN := $(OUT)/review_repro
REPRO_OBJS := $(PORTABLE_OBJS) $(OUT)/review_repro.o
CTOR_DRIVER_BIN := $(OUT)/ctor_compare_driver
CTOR_DRIVER_OBJS := $(PORTABLE_OBJS) $(OUT)/ctor_compare_driver.o

.PHONY: all run review-repro ctor-compare-driver preflight clean

all: run

# Refuse to run in a shell that already has CPATH set: that would mix the ARM
# target headers into a host build (or the reverse).
preflight:
	@test -z "$$CPATH" || { echo 'error: CPATH is set; run the host test with a clean env' >&2; exit 1; }

$(OUT):
	@mkdir -p ${OUT}

$(OUT)/%.o: $(RUNTIME_DIR)/%.c $(RUNTIME_DIR)/*.h | $(OUT)
	CPATH=$(GLIBC_HEADERS) $(CC) $(CFLAGS) -c $< -o $@

$(OUT)/host_test.o: host_test.c $(RUNTIME_DIR)/*.h | $(OUT)
	CPATH=$(GLIBC_HEADERS) $(CC) $(CFLAGS) -c $< -o $@

$(OUT)/review_repro.o: review_repro.c $(RUNTIME_DIR)/*.h | $(OUT)
	CPATH=$(GLIBC_HEADERS) $(CC) $(CFLAGS) -c $< -o $@

$(OUT)/ctor_compare_driver.o: ctor_compare_driver.c $(RUNTIME_DIR)/*.h | $(OUT)
	CPATH=$(GLIBC_HEADERS) $(CC) $(CFLAGS) -c $< -o $@

$(REPRO_BIN): $(REPRO_OBJS)
	CPATH=$(GLIBC_HEADERS) $(CC) $(CFLAGS) -o $@ $(REPRO_OBJS)

$(BIN): $(OBJS)
	CPATH=$(GLIBC_HEADERS) $(CC) $(CFLAGS) -o $@ $(OBJS)

run: preflight $(BIN)
	CPATH=$(GLIBC_HEADERS) $(BIN)

# Defect reproduction only: expected to FAIL before the fixes land, and to pass
# unchanged afterwards. Kept separate from `run` so it never gates the suite.
review-repro: preflight $(REPRO_BIN)
	CPATH=$(GLIBC_HEADERS) $(REPRO_BIN)

# Host-only constructor/stack comparison driver (new file; the old
# entry_compare_driver target and behaviour are unchanged).
$(CTOR_DRIVER_BIN): $(CTOR_DRIVER_OBJS)
	CPATH=$(GLIBC_HEADERS) $(CC) $(CFLAGS) -o $@ $(CTOR_DRIVER_OBJS)

ctor-compare-driver: preflight $(CTOR_DRIVER_BIN)

# --- paired-comparison driver (preparation only; never runs the original) -----
# Links the production portable sources and exports the real bounded-backend
# state for a future paired oracle comparison.  This batch only builds it and
# runs --help/--self-test with generated files; the original image is untouched.
.PHONY: entry-compare-driver

ENTRY_DRIVER_BIN := $(OUT)/entry_compare_driver
ENTRY_DRIVER_OBJS := $(addprefix $(OUT)/,$(PORTABLE_SRCS:.c=.o)) $(OUT)/entry_compare_driver.o

$(OUT)/entry_compare_driver.o: entry_compare_driver.c $(RUNTIME_DIR)/*.h | $(OUT)
	CPATH=$(GLIBC_HEADERS) $(CC) $(CFLAGS) -c $< -o $@

$(ENTRY_DRIVER_BIN): $(ENTRY_DRIVER_OBJS)
	CPATH=$(GLIBC_HEADERS) $(CC) $(CFLAGS) -o $@ $(ENTRY_DRIVER_OBJS)

entry-compare-driver: preflight $(ENTRY_DRIVER_BIN)

clean:
	rm -rf $(OUT)
