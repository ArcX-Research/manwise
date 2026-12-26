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

# Hardening follows the OpenSSF "Compiler Options Hardening Guide for C and C++".
# Every program built here gets each option below that this compiler and linker
# accept: the probe builds a small program once per make run and records every
# verdict in $(BUILD)/hardening/probe.log. HARDENING=0 adds nothing;
# HARDENING_EXTRA adds options after the probed ones. Sanitizer builds are never
# hardened, because _FORTIFY_SOURCE and -fno-strict-overflow hide what the
# sanitizers look for. `make hardening-flags` prints the options in effect.
# The probe gives the compiler its options in the order the build does: Clang
# takes an option its target lacks when a linker option follows the source file.
HARDENING ?= 1
HARDENING_EXTRA ?=
define HARDENING_PROBE
dir="$(BUILD)/hardening"; src="$$dir/probe.c"; exe="$$dir/probe"; log="$$dir/probe.log"; flags=""; fatal="";
mkdir -p "$$dir" && : > "$$log" || { echo "manwise: cannot write $$dir; building without hardening options" >&2; exit 0; };
printf '%s\n'
    '#include <stdio.h>'
    '#include <string.h>'
    '#if defined(MW_PROBE_FORTIFY)'
    '#if defined(__USE_FORTIFY_LEVEL)'
    '#define MW_PROBE_LEVEL __USE_FORTIFY_LEVEL'
    '#elif defined(_USE_FORTIFY_LEVEL)'
    '#define MW_PROBE_LEVEL _USE_FORTIFY_LEVEL'
    '#else'
    '#error this C library does not report the fortify level in effect'
    '#endif'
    '#if MW_PROBE_LEVEL != MW_PROBE_FORTIFY'
    '#error the requested fortify level is not in effect'
    '#endif'
    '#endif'
    '#if defined(MW_PROBE_ZERO_REGS) && defined(__clang__) && __clang_major__ < 16'
    '#error Clang before 16 miscompiles -fzero-call-used-regs'
    '#endif'
    'int main(int argc, char **argv) {'
    '    char text[64];'
    '    (void)argc;'
    '    snprintf(text, sizeof(text), "%s", argv[0]);'
    '    return puts(text) < 0;'
    '}' > "$$src";
try() { $(CC) $(CPPFLAGS) $(CFLAGS) $(WARN) $$flags "$$@" $$fatal "$$src" $(LDFLAGS) -o "$$exe" >> "$$log" 2>&1; };
add() {
    if ! try "$$@"; then echo "rejected: $$*" >> "$$log"; return 1; fi;
    for flag in "$$@"; do case "$$flag" in (-DMW_PROBE_*) ;; (*) flags="$$flags $$flag" ;; esac; done;
    echo "accepted: $$*" >> "$$log";
};
if ! try; then echo "manwise: the hardening probe cannot build a program with $(CC); see $$log. Building without hardening options." >&2; exit 0; fi;
for option in -Wl,--fatal-warnings -Wl,-fatal_warnings; do
    if [ -z "$$fatal" ] && try "$$option"; then fatal="$$option"; fi;
done;
echo "linker warnings are errors while probing: $${fatal:-no}" >> "$$log";
add -Wformat -Wformat=2 -Werror=format-security;
add -Wimplicit-fallthrough;
add -Werror=implicit -Werror=incompatible-pointer-types -Werror=int-conversion;
add -Wtrampolines;
add -Wbidi-chars=any;
add -DMW_PROBE_FORTIFY=3 -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=3 || add -DMW_PROBE_FORTIFY=2 -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=2;
add -fstrict-flex-arrays=3;
add -fstack-protector-strong || add -fstack-protector;
add -fstack-clash-protection;
add -fcf-protection=full;
add -mbranch-protection=standard;
add -DMW_PROBE_ZERO_REGS -fzero-call-used-regs=used-gpr;
add -ftrivial-auto-var-init=zero;
add -fzero-init-padding-bits=all;
add -fno-delete-null-pointer-checks;
add -fno-strict-overflow;
add -fno-strict-aliasing;
add -fPIE -pie || add -fPIE -Wl,-pie;
add -Wl,-z,relro;
add -Wl,-z,now;
add -Wl,-z,noexecstack;
add -Wl,--as-needed;
add -Wl,--no-copy-dt-needed-entries;
printf '%s' "$$flags"
endef
ifneq (,$(filter 0,$(HARDENING))$(findstring -fsanitize=,$(CFLAGS) $(LDFLAGS)))
HARDEN =
else
HARDENING_FLAGS = $(eval HARDENING_FLAGS := $(shell $(HARDENING_PROBE)))$(HARDENING_FLAGS)
HARDEN = $(HARDENING_FLAGS) $(HARDENING_EXTRA)
endif

# Fuzzing. Every tests/c/fuzz_*.c is a libFuzzer target. Its seeds are the files
# in tests/fuzz/<name>/ and its dictionary is tests/fuzz/<name>.dict. Corpora,
# logs and crash files stay in $(BUILD)/fuzz/<name>/. Apple's clang ships no
# libFuzzer, so a compiler that has it is looked for once: $(CC), clang, then
# Homebrew's LLVM. FUZZ_CC names one directly. Each target runs for FUZZ_SECONDS;
# FUZZ_TARGETS selects targets and FUZZ_OPTIONS adds libFuzzer options.
FUZZ_SECONDS ?= 60
FUZZ_OPTIONS ?=
FUZZ_TARGETS ?= $(patsubst tests/c/fuzz_%.c,%,$(sort $(wildcard tests/c/fuzz_*.c)))
FUZZ_FLAGS = -O1 -g -fno-omit-frame-pointer -U_FORTIFY_SOURCE -fsanitize=fuzzer,address,undefined -fno-sanitize-recover=undefined
define FUZZ_PROBE
dir="$(BUILD)/fuzz"; mkdir -p "$$dir" && : > "$$dir/probe.log" || exit 0;
printf '%s\n'
    '#include <stddef.h>'
    '#include <stdint.h>'
    'int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);'
    'int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) { return data && size > 4096; }' > "$$dir/probe.c";
for cc in "$(CC)" clang /opt/homebrew/opt/llvm/bin/clang /usr/local/opt/llvm/bin/clang; do
    if $$cc $(FUZZ_FLAGS) "$$dir/probe.c" -o "$$dir/probe" >> "$$dir/probe.log" 2>&1; then printf '%s' "$$cc"; exit 0; fi;
done
endef
FUZZ_CC ?= $(eval FUZZ_CC := $(shell $(FUZZ_PROBE)))$(FUZZ_CC)

.PHONY: all test sanitize install clean boundscope test-sdk hardening-flags check-hardening fuzz analyze
all: $(BUILD)/manwise

$(BUILD):
	mkdir -p "$@"

$(BUILD)/manwise: $(SOURCES) $(HEADERS) | $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(WARN) $(HARDEN) $(SOURCES) $(LDFLAGS) -o "$@"

$(BUILD)/check-%: tests/c/check_%.c $(LIBRARY) $(HEADERS) | $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(WARN) $(HARDEN) $< $(LIBRARY) $(LDFLAGS) -o "$@"

# The scripted viewer also serves the pages in tests/fixtures.
$(BUILD)/fake-man: tests/c/fake_man.c | $(BUILD)
	$(CC) $(CPPFLAGS) -DMW_FIXTURES='"$(abspath tests/fixtures)"' -DMW_STUBS='"$(abspath $(BUILD))/pages"' $(CFLAGS) $(WARN) $(HARDEN) $< $(LDFLAGS) -o "$@"

# The test server reads a scripted viewer and drops a stalled client sooner.
$(BUILD)/test-server: $(SOURCES) $(HEADERS) $(BUILD)/fake-man | $(BUILD)
	$(CC) $(CPPFLAGS) -DMW_MAN='"$(abspath $(BUILD)/fake-man)"' -DMW_FORMATTER='"$(abspath $(BUILD)/fake-man)"' -DMW_STALL_MS=1500.0 $(CFLAGS) $(WARN) $(HARDEN) $(SOURCES) $(LDFLAGS) -o "$@"

hardening-flags:
	@printf '%s\n' $(HARDEN)

# Reads the built program and fails when a protection this host can provide is missing.
check-hardening: $(BUILD)/manwise
	$(PYTHON) scripts/python/check_hardening.py --cc "$(CC)" "$(BUILD)/manwise"

$(BUILD)/fuzz/fuzz-%: tests/c/fuzz_%.c $(LIBRARY) $(HEADERS)
	@mkdir -p "$(BUILD)/fuzz"
	@if [ -z "$(FUZZ_CC)" ]; then echo "manwise: no compiler here can build a libFuzzer target. Tried $(CC), clang and Homebrew's LLVM; see $(BUILD)/fuzz/probe.log. Apple's clang ships no libFuzzer: install LLVM, set FUZZ_CC, or run make fuzz in the Linux image built from tests/Dockerfile." >&2; exit 1; fi
	$(FUZZ_CC) $(CPPFLAGS) $(FUZZ_FLAGS) $(WARN) $< $(LIBRARY) $(LDFLAGS) -o "$@"

# Runs each target on its seeds and then on new inputs until the time is up.
# Any crash, sanitizer report, failed invariant, leak or 10-second input fails.
fuzz: $(patsubst %,$(BUILD)/fuzz/fuzz-%,$(FUZZ_TARGETS))
	@set -e; for target in $(FUZZ_TARGETS); do \
	    dir="$(BUILD)/fuzz/$$target"; mkdir -p "$$dir/corpus" "$$dir/artifacts"; \
	    set -- "$$dir/corpus"; \
	    if [ -d "tests/fuzz/$$target" ]; then set -- "$$@" "tests/fuzz/$$target"; fi; \
	    if [ -f "tests/fuzz/$$target.dict" ]; then set -- "-dict=tests/fuzz/$$target.dict" "$$@"; fi; \
	    echo "fuzz $$target: $(FUZZ_SECONDS) seconds, log in $$dir/fuzz.log"; \
	    if "$(BUILD)/fuzz/fuzz-$$target" -max_total_time=$(FUZZ_SECONDS) -max_len=8192 -timeout=10 -rss_limit_mb=2048 \
	        -print_final_stats=1 "-artifact_prefix=$$dir/artifacts/" $(FUZZ_OPTIONS) "$$@" > "$$dir/fuzz.log" 2>&1; then \
	        grep -E '^#[0-9]+[[:space:]]+DONE|^stat::number_of_executed_units' "$$dir/fuzz.log"; \
	    else \
	        tail -n 60 "$$dir/fuzz.log"; echo "fuzz $$target: FAILED; the input that did it is in $$dir/artifacts/" >&2; exit 1; \
	    fi; \
	done

# Static analysis of the program's own sources; vendor/cjson is not analysed.
# The Clang static analyzer always runs, with $(CC) when that is Clang and with
# clang otherwise. GCC's analyzer also runs when $(CC) is GCC 13 or later.
# The security checkers are on, except the one that asks for C11 Annex K
# functions, which neither glibc nor Apple's C library provides.
ANALYZE_CLANG = --analyze --analyzer-output text -Xanalyzer -analyzer-werror -Xanalyzer -analyzer-checker=security \
    -Xanalyzer -analyzer-disable-checker=security.insecureAPI.DeprecatedOrUnsafeBufferHandling
ANALYZE_GCC = -O0 -U_FORTIFY_SOURCE -fanalyzer -c
# GCC counts the value dup2 returns as a new descriptor to close. In the child
# that value is the standard descriptor just filled, which the viewer inherits,
# so that one warning is off for process.c alone.
ANALYZE_GCC_SPAWN = -Wno-analyzer-fd-leak
analyze:
	@mkdir -p "$(BUILD)/analyze"; failed=0; \
	is() { printf '#if %s\nmanwise_yes\n#endif\n' "$$2" | $$1 -E -P -x c - 2>/dev/null | grep -q manwise_yes; }; \
	if is "$(CC)" 'defined(__clang__)'; then clang="$(CC)"; \
	elif command -v clang > /dev/null 2>&1; then clang=clang; \
	else echo "manwise: make analyze needs clang for the Clang static analyzer, and none was found" >&2; exit 1; fi; \
	for source in $(sort $(wildcard src/c/*.c)); do \
	    $$clang $(CPPFLAGS) $(WARN) $(ANALYZE_CLANG) "$$source" || failed=1; \
	done; \
	echo "Clang static analyzer ($$clang): $(words $(wildcard src/c/*.c)) files"; \
	if is "$(CC)" 'defined(__GNUC__) && !defined(__clang__) && __GNUC__ >= 13'; then \
	    for source in $(sort $(wildcard src/c/*.c)); do \
	        case "$$source" in (src/c/process.c) quiet="$(ANALYZE_GCC_SPAWN)" ;; (*) quiet="" ;; esac; \
	        $(CC) $(CPPFLAGS) $(WARN) $(ANALYZE_GCC) $$quiet "$$source" -o "$(BUILD)/analyze/$$(basename "$$source" .c).o" || failed=1; \
	    done; \
	    echo "GCC analyzer ($(CC)): $(words $(wildcard src/c/*.c)) files"; \
	else echo "GCC analyzer: not run, $(CC) is not GCC 13 or later"; fi; \
	if [ "$$failed" != 0 ]; then echo "manwise: static analysis reported findings" >&2; exit 1; fi; \
	echo "static analysis: no findings"

# macOS checks a new program the first time it runs, which can take seconds.
# Each program the timed tests start runs once first, so they do not pay for it.
test: $(BUILD)/manwise $(CHECKS) $(BUILD)/test-server
	set -e; for check in $(CHECKS); do "$$check" all; done
	"$(BUILD)/manwise" --version > /dev/null && "$(BUILD)/test-server" --version > /dev/null && "$(BUILD)/fake-man" > /dev/null
	$(PYTHON) tests/python/run.py "$(BUILD)"

sanitize:
	$(MAKE) test CC=clang BUILD=build/sanitize HARDENING=0 CFLAGS='-O1 -g -U_FORTIFY_SOURCE -fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer' LDFLAGS='-fsanitize=address,undefined'

boundscope:
	$(PYTHON) scripts/python/check_boundscope.py

test-sdk: $(BUILD)/manwise
	$(PYTHON) tests/python/test_sdk.py "$(BUILD)/manwise"

install: $(BUILD)/manwise
	install -d "$(DESTDIR)$(PREFIX)/bin"
	install -m 755 "$(BUILD)/manwise" "$(DESTDIR)$(PREFIX)/bin/manwise"

clean:
	rm -rf build
