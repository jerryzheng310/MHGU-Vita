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
#   make -C tests/runtime OUT=$PWD/build/psv-runtime/hosttest-v1

RUNTIME_DIR := $(abspath ../../src/runtime)
COMPAT_DIR  := $(abspath ../../src/compat/3ds)
PLATFORM_DIR := $(abspath ../../src/platform/vita)
ROOT := $(abspath ../..)
OUT ?= $(ROOT)/build/psv-runtime/hosttest-v1
CC ?= gcc

# Isolated glibc headers: the host's own /usr/include/sys is empty on this box.
GLIBC_HEADERS ?= $(ROOT)/build/verification-deps/ndm-suspend-six-v1/glibc-headers/usr/include

CFLAGS := -std=c11 -O2 -Wall -Wextra -Werror \
          -I$(RUNTIME_DIR) -I$(PLATFORM_DIR) -I$(COMPAT_DIR)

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
# srv_endpoint.o is the compat service endpoint + owned PID realm: a src/compat/3ds
# source, built by its own rule below with the same header dependencies as
# hle_bridge.o/kernel_objects.o.  The two new runtime TUs are the real SVC adapters that
# reference the service context, so they join PORTABLE_SRCS and are covered by the
# existing generic rule.  Every target in this file shares PORTABLE_OBJS, so the new
# references (gr_srv_context_*, gr_pi_attach_services, the reply-ledger init/fini and
# the kernel-mask registration) resolve once for host_test, review_repro, both drivers
# and every core test -- with the existing CFLAGS, which already carry -I$(COMPAT_DIR).
PORTABLE_OBJS := $(addprefix $(OUT)/,$(PORTABLE_SRCS:.c=.o)) \
                 $(OUT)/hle_bridge.o $(OUT)/kernel_objects.o $(OUT)/srv_endpoint.o
OBJS := $(PORTABLE_OBJS) $(OUT)/host_test.o
BIN := $(OUT)/host_test
REPRO_BIN := $(OUT)/review_repro
REPRO_OBJS := $(PORTABLE_OBJS) $(OUT)/review_repro.o
CTOR_DRIVER_BIN := $(OUT)/ctor_compare_driver
CTOR_DRIVER_OBJS := $(PORTABLE_OBJS) $(OUT)/ctor_compare_driver.o

.PHONY: test all run sanitize review-repro ctor-compare-driver preflight clean

test: run

all: run
sanitize: run

# Refuse to run in a shell that already has CPATH set: that would mix the ARM
# target headers into a host build (or the reverse).
preflight:
	@test -z "$$CPATH" || { echo 'error: CPATH is set; run the host test with a clean env' >&2; exit 1; }

$(OUT):
	@mkdir -p ${OUT}

$(OUT)/%.o: $(RUNTIME_DIR)/%.c $(RUNTIME_DIR)/*.h $(COMPAT_DIR)/*.h | $(OUT)
	CPATH=$(GLIBC_HEADERS) $(CC) $(CFLAGS) -c $< -o $@

$(OUT)/hle_bridge.o: $(COMPAT_DIR)/hle_bridge.c $(RUNTIME_DIR)/*.h $(COMPAT_DIR)/*.h | $(OUT)
	CPATH=$(GLIBC_HEADERS) $(CC) $(CFLAGS) -c $< -o $@

$(OUT)/kernel_objects.o: $(COMPAT_DIR)/kernel_objects.c $(RUNTIME_DIR)/*.h $(COMPAT_DIR)/*.h | $(OUT)
	CPATH=$(GLIBC_HEADERS) $(CC) $(CFLAGS) -c $< -o $@

# The compat service endpoint + owned PID realm (new): same rule shape as
# hle_bridge.o/kernel_objects.o, same CFLAGS and same CPATH isolation.
$(OUT)/srv_endpoint.o: $(COMPAT_DIR)/srv_endpoint.c $(RUNTIME_DIR)/*.h $(COMPAT_DIR)/*.h | $(OUT)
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
ENTRY_DRIVER_OBJS := $(addprefix $(OUT)/,$(PORTABLE_SRCS:.c=.o)) $(OUT)/hle_bridge.o $(OUT)/kernel_objects.o $(OUT)/entry_compare_driver.o

$(OUT)/entry_compare_driver.o: entry_compare_driver.c $(RUNTIME_DIR)/*.h | $(OUT)
	CPATH=$(GLIBC_HEADERS) $(CC) $(CFLAGS) -c $< -o $@

$(ENTRY_DRIVER_BIN): $(ENTRY_DRIVER_OBJS)
	CPATH=$(GLIBC_HEADERS) $(CC) $(CFLAGS) -o $@ $(ENTRY_DRIVER_OBJS)

entry-compare-driver: preflight $(ENTRY_DRIVER_BIN)

clean:
	rm -rf $(OUT)

# --- platform-init SVC prefix core test (step3 gate) ------------------------
# Generated-code fixture only; does NOT run the original image or session.
.PHONY: prefix-core-test

PREFIX_TEST_BIN := $(OUT)/svc_prefix_test
PREFIX_TEST_OBJS := $(PORTABLE_OBJS) $(OUT)/svc_prefix_test.o

$(OUT)/svc_prefix_test.o: svc_prefix_test.c $(RUNTIME_DIR)/*.h | $(OUT)
	CPATH=$(GLIBC_HEADERS) $(CC) $(CFLAGS) -c $< -o $@

$(PREFIX_TEST_BIN): $(PREFIX_TEST_OBJS)
	CPATH=$(GLIBC_HEADERS) $(CC) $(CFLAGS) -o $@ $(PREFIX_TEST_OBJS)

prefix-core-test: preflight $(PREFIX_TEST_BIN)
	CPATH=$(GLIBC_HEADERS) $(PREFIX_TEST_BIN)

# --- kernel SVC (CreateAddressArbiter) core test ----------------------------
# Generated-code fixture only: the host fixture supplies synthetic pinned words.
# It does NOT run the original image, a device or a session by itself.
.PHONY: kernel-svc-test

KERNEL_SVC_TEST_BIN := $(OUT)/kernel_svc_test
KERNEL_SVC_TEST_OBJS := $(PORTABLE_OBJS) $(OUT)/kernel_svc_test.o
# The fixture writes the MAX-case report here as a real file so a reviewer can
# json.loads the exact bytes the formatter produced in this build.
KERNEL_JSON_OUT ?= $(OUT)/kernel-report-max.json

$(OUT)/kernel_svc_test.o: kernel_svc_test.c $(RUNTIME_DIR)/*.h $(COMPAT_DIR)/*.h | $(OUT)
	CPATH=$(GLIBC_HEADERS) $(CC) $(CFLAGS) -c $< -o $@

$(KERNEL_SVC_TEST_BIN): $(KERNEL_SVC_TEST_OBJS)
	CPATH=$(GLIBC_HEADERS) $(CC) $(CFLAGS) -o $@ $(KERNEL_SVC_TEST_OBJS)

kernel-svc-test: preflight $(KERNEL_SVC_TEST_BIN)
	CPATH=$(GLIBC_HEADERS) $(KERNEL_SVC_TEST_BIN) --json-out=$(KERNEL_JSON_OUT)

# --- arbiter wrapper profile core test -----------------------------------------
# Generated-code fixture only.  The fixture supplies the pinned prefix words AND
# the four pinned wrapper words at 0x0012b118..0x0012b124, so the real dispatcher
# decodes them itself; it does NOT run the original image, a device or a session
# by itself.
.PHONY: arbiter-wrapper-test

ARBITER_WRAPPER_TEST_BIN := $(OUT)/arbiter_wrapper_test
ARBITER_WRAPPER_TEST_OBJS := $(PORTABLE_OBJS) $(OUT)/arbiter_wrapper_test.o

$(OUT)/arbiter_wrapper_test.o: arbiter_wrapper_test.c $(RUNTIME_DIR)/*.h $(COMPAT_DIR)/*.h | $(OUT)
	CPATH=$(GLIBC_HEADERS) $(CC) $(CFLAGS) -c $< -o $@

$(ARBITER_WRAPPER_TEST_BIN): $(ARBITER_WRAPPER_TEST_OBJS)
	CPATH=$(GLIBC_HEADERS) $(CC) $(CFLAGS) -o $@ $(ARBITER_WRAPPER_TEST_OBJS)

arbiter-wrapper-test: preflight $(ARBITER_WRAPPER_TEST_BIN)
	CPATH=$(GLIBC_HEADERS) $(ARBITER_WRAPPER_TEST_BIN)

# --- arbiter CALLER profile core test -----------------------------------------
# Generated-code fixture only.  The fixture supplies the pinned prefix, the four
# wrapper words AND the five pinned caller words at 0x0012aac4..0x0012aad4, so
# the real dispatcher/decoder executes them itself; it does NOT run the original
# image, a device or a session by itself.
.PHONY: arbiter-caller-test

ARBITER_CALLER_TEST_BIN := $(OUT)/arbiter_caller_test
ARBITER_CALLER_TEST_OBJS := $(PORTABLE_OBJS) $(OUT)/arbiter_caller_test.o

$(OUT)/arbiter_caller_test.o: arbiter_caller_test.c $(RUNTIME_DIR)/*.h $(COMPAT_DIR)/*.h | $(OUT)
	CPATH=$(GLIBC_HEADERS) $(CC) $(CFLAGS) -c $< -o $@

$(ARBITER_CALLER_TEST_BIN): $(ARBITER_CALLER_TEST_OBJS)
	CPATH=$(GLIBC_HEADERS) $(CC) $(CFLAGS) -o $@ $(ARBITER_CALLER_TEST_OBJS)

arbiter-caller-test: preflight $(ARBITER_CALLER_TEST_BIN)
	CPATH=$(GLIBC_HEADERS) $(ARBITER_CALLER_TEST_BIN)

# --- arbiter TLS helper profile core test -------------------------------------
# Synthetic fixture only.  The fixture supplies the pinned prefix, the four
# wrapper words, the five caller words AND the five helper words at
# 0x0012aae4..0x0012ab88 plus the mapped TLS region, so the real dispatcher,
# the real guest map and the real session/step lifecycle execute them; it does
# NOT run the original image, a device or the Vita host's TLS.
.PHONY: arbiter-tls-test

ARBITER_TLS_TEST_BIN := $(OUT)/arbiter_tls_test
ARBITER_TLS_TEST_OBJS := $(PORTABLE_OBJS) $(OUT)/arbiter_tls_test.o

$(OUT)/arbiter_tls_test.o: arbiter_tls_test.c $(RUNTIME_DIR)/*.h $(COMPAT_DIR)/*.h | $(OUT)
	CPATH=$(GLIBC_HEADERS) $(CC) $(CFLAGS) -c $< -o $@

$(ARBITER_TLS_TEST_BIN): $(ARBITER_TLS_TEST_OBJS)
	CPATH=$(GLIBC_HEADERS) $(CC) $(CFLAGS) -o $@ $(ARBITER_TLS_TEST_OBJS)

arbiter-tls-test: preflight $(ARBITER_TLS_TEST_BIN)
	CPATH=$(GLIBC_HEADERS) $(ARBITER_TLS_TEST_BIN)

# --- continuous A32 startup profile core test ---------------------------------
# Synthetic fixture only.  The fixture supplies the pinned prefix/wrapper/caller/
# helper words AND the real next startup chain (pool init -> 0x002e6034 -> the
# ldrex/strex lock word -> back to the restored PC), plus a second synthetic
# program at unrelated PCs, so the real dispatcher, the real guest map, the real
# reservation and the real session/step lifecycle execute them; it does NOT run
# the original image, a device, Unicorn or the Vita host's TLS.
.PHONY: startup-test

STARTUP_TEST_BIN := $(OUT)/startup_test
STARTUP_TEST_OBJS := $(PORTABLE_OBJS) $(OUT)/startup_test.o

$(OUT)/startup_test.o: startup_test.c $(RUNTIME_DIR)/*.h $(COMPAT_DIR)/*.h | $(OUT)
	CPATH=$(GLIBC_HEADERS) $(CC) $(CFLAGS) -c $< -o $@

$(STARTUP_TEST_BIN): $(STARTUP_TEST_OBJS)
	CPATH=$(GLIBC_HEADERS) $(CC) $(CFLAGS) -o $@ $(STARTUP_TEST_OBJS)

startup-test: preflight $(STARTUP_TEST_BIN)
	CPATH=$(GLIBC_HEADERS) $(STARTUP_TEST_BIN)
