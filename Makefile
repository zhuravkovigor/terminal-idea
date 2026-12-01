# ted — terminal editor
# Usage:
#   make            release build  -> build/ted
#   make test       build and run unit tests
#   make debug      build with ASan + UBSan -> build/debug/ted
#   make debug-test run unit tests under sanitizers
#   make keys       run the interactive key tester
#   make smoke      end-to-end test of `ted --keys` in a pseudo-terminal (Linux)
#   make format     reformat sources; make format-check only checks
#   make install    install to $(PREFIX)/bin (default /usr/local)
#
# EXTRA_CFLAGS is appended to every compile, e.g. make EXTRA_CFLAGS=-Werror (used by CI).

CC      ?= cc
PREFIX  ?= /usr/local
BUILD   ?= build

CSTD    := -std=c17
WARN    := -Wall -Wextra -Wpedantic -Wshadow -Wstrict-prototypes -Wmissing-prototypes
DEFS    := -D_POSIX_C_SOURCE=200809L -D_DEFAULT_SOURCE -D_DARWIN_C_SOURCE
CFLAGS  ?= -O2 -g
ALL_CFLAGS = $(CSTD) $(WARN) $(DEFS) $(CFLAGS) $(EXTRA_CFLAGS) -MMD -MP
FORMAT_SRC = $(wildcard src/*.c src/*.h tests/*.c)

SRC      := $(wildcard src/*.c)
OBJ      := $(SRC:src/%.c=$(BUILD)/%.o)
LIB_OBJ  := $(filter-out $(BUILD)/main.o,$(OBJ))
TEST_SRC := $(wildcard tests/*.c)
TEST_BIN := $(TEST_SRC:tests/%.c=$(BUILD)/tests/%)

SANITIZE := -fsanitize=address,undefined -fno-omit-frame-pointer

.PHONY: all test debug debug-test keys smoke install clean format format-check

all: $(BUILD)/ted

$(BUILD)/ted: $(OBJ)
	$(CC) $(ALL_CFLAGS) $(LDFLAGS) -o $@ $^

$(BUILD)/%.o: src/%.c | $(BUILD)
	$(CC) $(ALL_CFLAGS) -c $< -o $@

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

keys: $(BUILD)/ted
	./$(BUILD)/ted --keys

smoke: $(BUILD)/ted
	sh tests/smoke_keys.sh ./$(BUILD)/ted

install: $(BUILD)/ted
	install -d $(DESTDIR)$(PREFIX)/bin
	install -m 755 $(BUILD)/ted $(DESTDIR)$(PREFIX)/bin/ted

clean:
	rm -rf build

format:
	clang-format -i $(FORMAT_SRC)

format-check:
	clang-format --dry-run --Werror $(FORMAT_SRC)

-include $(OBJ:.o=.d) $(TEST_BIN:=.d)
