# ted — a terminal code editor for humans

[![CI](https://github.com/zhuravkovigor/terminal-idea/actions/workflows/ci.yml/badge.svg)](https://github.com/zhuravkovigor/terminal-idea/actions/workflows/ci.yml)

**English** · [Русский](README.ru.md)

`ted` is a code editor that lives in your terminal and behaves like VS Code from
the first second: `Ctrl+S` saves, `Ctrl+Z` undoes, `Ctrl+C`/`Ctrl+V` copy and
paste, the mouse works, and a command palette lets you find any action by name.
No modes, nothing to memorise.

It is for people who want the speed and reach of a terminal editor — over SSH,
inside containers, in tmux — without first learning vim.

> **Status: 0.0.1, early foundation.** The terminal layer, input decoder, text
> buffer with undo/redo and the screen renderer are done. `ted FILE` opens a
> read-only, scrollable preview; editing is the next step.
> The vision and roadmap are in [PLAN.md](PLAN.md) (Russian).

## Goals

- **Zero learning curve.** Keybindings everyone already knows from browsers and IDEs.
- **Discoverable.** Every command is reachable from a searchable command palette.
- **Fast.** Starts in milliseconds, never lags while typing, opens files of hundreds of megabytes.
- **Never loses work.** Atomic saves, recovery after a crash or a dropped SSH session.
- **Small and portable.** One C binary with no runtime dependencies beyond libc; Linux, macOS and the BSDs.

## Building

You need a C23 compiler (gcc ≥ 13 or clang ≥ 16) and `make`.

```bash
make            # release build -> build/ted
make test       # unit tests
make debug-test # unit tests under AddressSanitizer + UndefinedBehaviorSanitizer
make analyze    # static analysis with gcc -fanalyzer
make smoke      # end-to-end test of `ted --keys` in a pseudo-terminal (Linux)
make keys       # run the key tester
make format     # format the code (clang-format 22)
make check      # everything CI runs, in ~5 s
```

### Before you push

Run this once after cloning:

```bash
make hooks
```

It installs a `pre-push` git hook that runs `make check` on the commits being
pushed (exported to a temporary directory, so uncommitted edits don't affect
the result). If any check fails, nothing is pushed — broken code never reaches
CI. A check whose tool is missing locally (for example clang-format of a
different major version) is skipped with a note; CI still runs it.
In an emergency: `git push --no-verify`.

## Usage

```bash
build/ted path/to/file   # read-only preview for now
```

Scroll with the arrows, `PgUp`/`PgDn`, `Ctrl+Home`/`Ctrl+End` or the mouse
wheel; `Ctrl+Q` quits.

## Key tester

```bash
build/ted --keys
```

Shows how your terminal reports keys, mouse, paste and focus: a readable event
name (`Ctrl+Shift+Left`) plus the raw bytes. `Ctrl+Q` quits. Useful when a
shortcut "doesn't work" in a particular terminal or inside tmux.

## Architecture

| File | What it does |
|---|---|
| `src/term.c` | Raw mode, alternate screen, mouse, bracketed paste, focus events, kitty keyboard protocol. Restores the terminal on exit, crash and `SIGHUP`. |
| `src/input.c` | Input decoder: keys with modifiers (xterm, kitty, rxvt, Linux console), UTF-8, SGR/X10 mouse, paste, lone-Esc timeout. Pure parser with no I/O, fully unit-tested. |
| `src/buffer.c` | Text storage: a piece table kept in a balanced tree (treap). Insert, delete and line lookup in O(log n); file loading and atomic saving. |
| `src/undo.c` | Undo/redo. Each change is stored as a swap of pieces, so history never copies text. Typing is grouped by word, Backspace runs by run, and callers can group arbitrary edits. |
| `src/render.c` | Screen renderer: the UI draws each frame into a cell grid; only the cells that changed since the last frame are sent to the terminal, inside a synchronized update (no flicker). Handles wide CJK/emoji characters and combining marks. |
| `src/editor.c` | The editor loop: reads input, updates state, draws the frame. Currently a read-only viewer with line numbers and a status bar. |
| `src/utf8.c` | UTF-8 encoding/decoding and terminal character widths. |
| `src/util.c` | `xmalloc`, `fatal`, bounded `bprintf`. |
| `src/main.c` | Entry point, `--keys`. |
| `tests/` | Unit tests, including randomised tests that check the buffer and undo history against a plain-string model and feed the renderer's output through a small terminal emulator; end-to-end tests in a pseudo-terminal. |

Performance on a 95 MB, 2-million-line file: load in ~50 ms, any edit or
line lookup in ~2–3 µs even after 300 000 random edits.

## Code quality rules

Quality is enforced by tools, not by review comments:

- **C23** (`-std=c23`): `bool`, `nullptr`, `[[nodiscard]]`, `[[noreturn]]`, `static_assert`.
- **Every warning is an error**, always — there is no switch to turn `-Werror` off.
  The warning set includes `-Wconversion`, `-Wsign-conversion`, `-Wshadow`,
  `-Wvla`, `-Wimplicit-fallthrough`, `-Wcast-qual`, `-Wformat=2`, `-Wnull-dereference`
  and compiler-specific checks (see the [Makefile](Makefile)).
- **`[[nodiscard]]`** on functions whose result must be checked (saving a file,
  loading a file, allocating, decoding input).
- **Hardened builds**: `_FORTIFY_SOURCE=3`, `-fstack-protector-strong`.
- **Static analysis**: `gcc -fanalyzer` must pass with zero findings.
- **Sanitizers**: all tests also run under ASan + UBSan, and any finding fails the run.
- **Formatting**: `clang-format`, checked in CI.

CI ([.github/workflows/ci.yml](.github/workflows/ci.yml)) runs all of the above
on every push and pull request, on Linux (gcc and clang) and macOS.

## Conventions

- C23 + POSIX, no external dependencies.
- Code and comments are in English. The design notes in `PLAN.md` are in Russian.

## License

Not chosen yet (MIT or BSD-2-Clause are the candidates).
