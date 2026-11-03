# Tests entry point: delegates to the runtime portable-core test suite.
# The old UI/input test targets are removed; only the runtime host tests remain.
# shellcheck disable=SC2086

.PHONY: test sanitize clean

test:
	$(MAKE) -C runtime test

sanitize:
	$(MAKE) -C runtime sanitize

clean:
	$(MAKE) -C runtime clean
