# Standalone host build for the recovered native platform glue.
#
#   src/recompiled/svc_platform.c        - the recovered native functions
#   tests/recompiled/svc_platform_test.c - controlled host fixtures
#
# This build compiles EXACTLY those two translation units.  It never sees the
# old 3DS-facing runtime sources (no backend_entry_*, no runtime_run, no guest
# map, no PI model), so a missing old symbol cannot be masked by a wider link
# line.  Cross compiling for Vita is a separate, parent-owned step with its own
# SDK flags: nothing here guesses the SDK layout or installs anything.
#
# NOTE FOR LINTERS: this is a GNU Makefile, not a shell script.  `:=`
# assignments and `$(fn ...)` calls are make syntax; the shell only ever sees
# fully expanded recipe lines.
#
# Header universes stay apart on purpose: this host build uses the project's
# isolated glibc headers via CPATH, exactly like the existing host test suites.
# A leaked CPATH into an ARM compile (or the reverse) is contamination, so
# `preflight` refuses to run with CPATH already set in the environment.
#
# Usage (from the repo root), always with a FRESH output directory:
#   make -C tests/recompiled check OUT=$PWD/build/psv-recompiled/hosttest-v1

RECOMPILED_DIR := $(abspath ../../src/recompiled)
TEST_DIR := $(abspath .)
ROOT := $(abspath ../..)
CC ?= gcc
AR ?= ar
OUT ?= $(ROOT)/build/psv-recompiled/svc-platform-hosttest-v1

# Isolated glibc headers (same known project location the other host suites use).
# Override GLIBC_HEADERS on the command line if the overlay lives elsewhere.
GLIBC_HEADERS ?= $(ROOT)/build/verification-deps/ndm-suspend-six-v1/glibc-headers/usr/include

# Only the new slice is on the include path; the production file is compiled
# with exactly the warnings the parent's review gate expects.
CFLAGS := -std=c11 -O2 -Wall -Wextra -Werror -I$(RECOMPILED_DIR)

PROD_OBJ := $(OUT)/svc_platform.o
TEST_OBJ := $(OUT)/svc_platform_test.o
LIB := $(OUT)/libsvc_platform.a
BIN := $(OUT)/svc_platform_host_test

.PHONY: all check preflight lib

all: check

# Refuse a contaminated environment: a pre-set CPATH would mix header universes.
preflight:
	@test -z "$$CPATH" || { echo 'error: CPATH is set; run this host build from a clean environment' >&2; exit 1; }

$(OUT):
	@mkdir -p $(OUT)

$(PROD_OBJ): $(RECOMPILED_DIR)/svc_platform.c $(RECOMPILED_DIR)/svc_platform.h | $(OUT)
	CPATH=$(GLIBC_HEADERS) $(CC) $(CFLAGS) -c $< -o $@

$(TEST_OBJ): $(TEST_DIR)/svc_platform_test.c $(RECOMPILED_DIR)/svc_platform.h | $(OUT)
	CPATH=$(GLIBC_HEADERS) $(CC) $(CFLAGS) -c $< -o $@

$(BIN): $(PROD_OBJ) $(TEST_OBJ)
	CPATH=$(GLIBC_HEADERS) $(CC) $(CFLAGS) -o $@ $(PROD_OBJ) $(TEST_OBJ)

# The formal entry point the parent runs; the build happens first so a compile
# failure is never reported as a test failure.
check: preflight $(BIN)
	CPATH=$(GLIBC_HEADERS) $(BIN)

# Host archive for later symbol/identity inspection (nm).  Not a Vita artifact.
$(LIB): $(PROD_OBJ)
	$(AR) rcs $@ $(PROD_OBJ)

lib: preflight $(LIB)
