CC = cc
PYTHON ?= python3
BUILD ?= build
PREFIX ?= /usr/local
CFLAGS ?= -O2 -g
WARN = -std=c11 -Wall -Wextra -Wpedantic -Wconversion -Wshadow -Wstrict-prototypes -Wmissing-prototypes -Werror
CPPFLAGS += -D_POSIX_C_SOURCE=200809L -D_XOPEN_SOURCE=700 -D_DARWIN_C_SOURCE -D_DEFAULT_SOURCE -DCJSON_NESTING_LIMIT=32 -Isrc/include -Ivendor/cjson
# Every file in src/c is part of the program; C harnesses are tests/c/check_*.c.
LIBRARY = $(filter-out src/c/main.c,$(sort $(wildcard src/c/*.c))) vendor/cjson/cJSON.c
SOURCES = src/c/main.c $(LIBRARY)
HEADERS = $(wildcard src/include/*.h) vendor/cjson/cJSON.h
CHECKS = $(patsubst tests/c/check_%.c,$(BUILD)/check-%,$(sort $(wildcard tests/c/check_*.c)))

.PHONY: all test sanitize install clean boundscope test-sdk
all: $(BUILD)/manwise

$(BUILD):
	mkdir -p "$@"

$(BUILD)/manwise: $(SOURCES) $(HEADERS) | $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(WARN) $(SOURCES) $(LDFLAGS) -o "$@"

$(BUILD)/check-%: tests/c/check_%.c $(LIBRARY) $(HEADERS) | $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(WARN) $< $(LIBRARY) $(LDFLAGS) -o "$@"

# The scripted viewer also serves the pages in tests/fixtures.
$(BUILD)/fake-man: tests/c/fake_man.c | $(BUILD)
	$(CC) $(CPPFLAGS) -DMW_FIXTURES='"$(abspath tests/fixtures)"' -DMW_STUBS='"$(abspath $(BUILD))/pages"' $(CFLAGS) $(WARN) $< $(LDFLAGS) -o "$@"

# The test server reads a scripted viewer and drops a stalled client sooner.
$(BUILD)/test-server: $(SOURCES) $(HEADERS) $(BUILD)/fake-man | $(BUILD)
	$(CC) $(CPPFLAGS) -DMW_MAN='"$(abspath $(BUILD)/fake-man)"' -DMW_FORMATTER='"$(abspath $(BUILD)/fake-man)"' -DMW_STALL_MS=1500.0 $(CFLAGS) $(WARN) $(SOURCES) $(LDFLAGS) -o "$@"

test: $(BUILD)/manwise $(CHECKS) $(BUILD)/test-server
	set -e; for check in $(CHECKS); do "$$check" all; done
	$(PYTHON) tests/python/run.py "$(BUILD)"

sanitize:
	$(MAKE) test CC=clang BUILD=build/sanitize CFLAGS='-O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer' LDFLAGS='-fsanitize=address,undefined'

boundscope:
	$(PYTHON) scripts/python/check_boundscope.py

test-sdk: $(BUILD)/manwise
	$(PYTHON) tests/python/test_sdk.py "$(BUILD)/manwise"

install: $(BUILD)/manwise
	install -d "$(DESTDIR)$(PREFIX)/bin"
	install -m 755 "$(BUILD)/manwise" "$(DESTDIR)$(PREFIX)/bin/manwise"

clean:
	rm -rf build
