# ted — terminal editor
# Usage:
#   make            release build  -> build/ted
#   make test       build and run unit tests
#   make debug      build with ASan + UBSan -> build/debug/ted
#   make debug-test run unit tests under sanitizers
#   make analyze    static analysis (gcc -fanalyzer), warnings are errors
#   make keys       run the interactive key tester
#   make smoke      end-to-end tests in a pseudo-terminal (Linux): key tester, viewer
#   make format     reformat sources; make format-check only checks
#   make check      everything CI runs (format, build, tests, sanitizers, analyzer, smoke)
#   make hooks      install the git pre-push hook that runs `make check` before every push
#   make install    install to $(PREFIX)/bin (default /usr/local)
#
# Code quality rules are enforced by the compiler: the project is C23 and every
# warning below is an error. There is deliberately no switch to turn -Werror off;
# fix the code (or, in a justified case, silence one spot explicitly).

CC      ?= cc
PREFIX  ?= /usr/local
BUILD   ?= build

# C23. Older compilers that predate the final name only know -std=c2x.
CSTD := $(shell printf 'int x;' | $(CC) -std=c23 -x c -fsyntax-only - 2>/dev/null \
          && echo -std=c23 || echo -std=c2x)

IS_CLANG := $(shell $(CC) --version 2>/dev/null | grep -qi clang && echo 1)

WARN := -Werror -Wall -Wextra -Wpedantic \
        -Wshadow -Wstrict-prototypes -Wmissing-prototypes -Wold-style-definition \
        -Wconversion -Wsign-conversion -Wdouble-promotion -Wfloat-equal \
        -Wformat=2 -Wcast-qual -Wwrite-strings -Wpointer-arith -Wvla -Wundef \
        -Wimplicit-fallthrough -Wredundant-decls -Wnull-dereference

ifeq ($(IS_CLANG),1)
WARN += -Wcomma -Wcast-align -Wunreachable-code-aggressive -Wassign-enum
else
WARN += -Wlogical-op -Wduplicated-cond -Wduplicated-branches -Wcast-align=strict \
        -Wformat-overflow=2 -Wformat-truncation=2
endif

DEFS    := -D_POSIX_C_SOURCE=200809L -D_DEFAULT_SOURCE -D_DARWIN_C_SOURCE
HARDEN  := -fstack-protector-strong
CFLAGS  ?= -O2 -g -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=3
BASE_CFLAGS = $(CSTD) $(WARN) $(DEFS) $(HARDEN) $(CFLAGS) $(EXTRA_CFLAGS)
ALL_CFLAGS  = $(BASE_CFLAGS) -MMD -MP
FORMAT_SRC  = $(wildcard src/*.c src/*.h tests/*.c)

SRC      := $(wildcard src/*.c)
# Languages for syntax highlighting: runtime/syntax/*.syntax compiled into the binary.
SYNTAX   := $(sort $(wildcard runtime/syntax/*.syntax))
GEN_OBJ  := $(BUILD)/syntax_builtin.o
OBJ      := $(SRC:src/%.c=$(BUILD)/%.o) $(GEN_OBJ)
LIB_OBJ  := $(filter-out $(BUILD)/main.o,$(OBJ))
TEST_SRC := $(wildcard tests/*.c)
TEST_BIN := $(TEST_SRC:tests/%.c=$(BUILD)/tests/%)
ANALYZE_OK := $(patsubst %.c,$(BUILD)/analyze/%.ok,$(SRC) $(TEST_SRC))

SANITIZE := -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer

.PHONY: all test debug debug-test analyze check hooks keys smoke install clean format format-check

all: $(BUILD)/ted

$(BUILD)/ted: $(OBJ)
	$(CC) $(ALL_CFLAGS) $(LDFLAGS) -o $@ $^

$(BUILD)/%.o: src/%.c | $(BUILD)
	$(CC) $(ALL_CFLAGS) -c $< -o $@

$(BUILD)/syntax_builtin.c: $(SYNTAX) scripts/embed_syntax.sh | $(BUILD)
	sh scripts/embed_syntax.sh $(SYNTAX) > $@

$(GEN_OBJ): $(BUILD)/syntax_builtin.c
	$(CC) $(ALL_CFLAGS) -Isrc -c $< -o $@

$(BUILD)/tests/%: tests/%.c $(LIB_OBJ) | $(BUILD)/tests
	$(CC) $(ALL_CFLAGS) -Isrc $(LDFLAGS) -o $@ $(filter %.c %.o,$^)

$(BUILD) $(BUILD)/tests:
	mkdir -p $@

test: $(TEST_BIN)
	@for t in $(TEST_BIN); do ./$$t || exit 1; done

debug:
	$(MAKE) BUILD=build/debug CFLAGS="-O0 -g3 $(SANITIZE)" LDFLAGS="$(SANITIZE)"

debug-test:
	$(MAKE) BUILD=build/debug CFLAGS="-O0 -g3 $(SANITIZE)" LDFLAGS="$(SANITIZE)" test

# One stamp per file: runs in parallel with -j and only re-analyzes what changed.
analyze: $(ANALYZE_OK)

$(BUILD)/analyze/%.ok: %.c
	@mkdir -p $(dir $@)
	@echo "analyze $<"
	@$(CC) $(BASE_CFLAGS) -Isrc -fanalyzer -MMD -MP -MF $@.d -MT $@ -c $< -o /dev/null
	@touch $@

check:
	@sh scripts/check.sh

hooks:
	git config core.hooksPath .githooks
	@echo "pre-push hook installed: every push now runs 'make check' first"

keys: $(BUILD)/ted
	./$(BUILD)/ted --keys

smoke: $(BUILD)/ted
	@for t in tests/smoke_*.sh; do echo "== $$t"; sh $$t ./$(BUILD)/ted || exit 1; done

install: $(BUILD)/ted
	install -d $(DESTDIR)$(PREFIX)/bin
	install -m 755 $(BUILD)/ted $(DESTDIR)$(PREFIX)/bin/ted

clean:
	rm -rf build

format:
	clang-format -i $(FORMAT_SRC)

format-check:
	clang-format --dry-run --Werror $(FORMAT_SRC)

-include $(OBJ:.o=.d) $(TEST_BIN:=.d) $(ANALYZE_OK:=.d)
