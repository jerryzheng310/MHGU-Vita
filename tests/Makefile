# Integration tests for the input<->UI chain (P1D single-screen demo).
#
#   make test      - strict C11, -Wall -Wextra -Werror, run both suites
#   make sanitize  - ASan+UBSan rebuild and run (real toolchain support)
#
# Both suites drive the same harness.h frame driver, i.e. the real
# hunter_input_update() -> single_screen_update() chain used by the demo.

CC       ?= cc
CROOT    := ..
CFLAGS   := -std=c11 -Wall -Wextra -Werror -I$(CROOT)/src
SANFLAGS := -std=c11 -Wall -Wextra -Werror -I$(CROOT)/src \
            -fsanitize=address,undefined -fno-omit-frame-pointer -g
SRCS     := $(CROOT)/src/input/hunter_input.c \
            $(CROOT)/src/ui/single_screen.c
OUT      := out
BIN      := test_input test_ui
ASAN_OPTS:= ASAN_OPTIONS=halt_on_error=1:detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1

.PHONY: all test sanitize clean
all: test

test: $(OUT) $(BIN)
	./test_input
	./test_ui

sanitize: $(OUT) test_input_san test_ui_san
	$(ASAN_OPTS) ./test_input_san
	$(ASAN_OPTS) ./test_ui_san

$(OUT):
	mkdir -p $(OUT)

test_input: test_input.c harness.h $(SRCS)
	$(CC) $(CFLAGS) test_input.c $(SRCS) -o $@

test_ui: test_ui.c harness.h $(SRCS)
	$(CC) $(CFLAGS) test_ui.c $(SRCS) -o $@

test_input_san: test_input.c harness.h $(SRCS)
	$(CC) $(SANFLAGS) test_input.c $(SRCS) -o $@

test_ui_san: test_ui.c harness.h $(SRCS)
	$(CC) $(SANFLAGS) test_ui.c $(SRCS) -o $@

clean:
	rm -f $(BIN) test_input_san test_ui_san $(OUT)/field.ppm $(OUT)/menu.ppm
