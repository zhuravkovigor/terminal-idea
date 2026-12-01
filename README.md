# ted — a terminal code editor for humans

[![CI](https://github.com/zhuravkovigor/terminal-idea/actions/workflows/ci.yml/badge.svg)](https://github.com/zhuravkovigor/terminal-idea/actions/workflows/ci.yml)

**English** · [Русский](README.ru.md)

`ted` is a code editor that lives in your terminal and behaves like VS Code from
the first second: `Ctrl+S` saves, `Ctrl+Z` undoes, `Ctrl+C`/`Ctrl+V` copy and
paste, the mouse works, and a command palette lets you find any action by name.
No modes, nothing to memorise.

It is for people who want the speed and reach of a terminal editor — over SSH,
inside containers, in tmux — without first learning vim.

> **Status: 0.0.1, early but usable.** `ted FILE` edits and saves files, with
> selection, the system clipboard, syntax highlighting and search.
> Replace (`Ctrl+H`) and the command palette are next.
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
build/ted path/to/file   # a missing file is created on the first save
```

| Keys | Action |
|---|---|
| arrows, `Home`/`End`, `PgUp`/`PgDn` | move (`Home` toggles between the first non-blank character and column 1) |
| `Ctrl+←`/`Ctrl+→`, `Ctrl+Home`/`Ctrl+End` | move by word / to the start or end of the file |
| `Backspace`/`Delete`, `Ctrl+Backspace`/`Ctrl+Delete` | delete a character / a word |
| `Enter`, `Tab`, `Shift+Tab` | new line keeping the indentation, indent, outdent |
| `Shift`+any movement, `Ctrl+A`, `Esc` | select, select all, clear the selection |
| `Ctrl+C`, `Ctrl+X`, `Ctrl+V` | copy, cut, paste; without a selection — the whole line |
| `Tab`, `Shift+Tab` on a selection | indent / outdent the selected lines |
| `Ctrl+F` | find: matches are highlighted as you type; `Enter` / `Shift+Enter` (or `↓` / `↑`) next / previous, `Alt+C` match case, `Alt+W` whole word, `Esc` closes and keeps the match selected |
| `F3`, `Shift+F3` | find the next / previous match again |
| `Ctrl+S` | save |
| `Ctrl+Z`, `Ctrl+Y` or `Ctrl+Shift+Z` | undo, redo |
| `Ctrl+Q` | quit (asks first if there are unsaved changes) |
| mouse | click, drag to select, `Shift`+click to extend, double click selects a word, triple click a line, wheel scrolls |

Syntax highlighting is built in for C, C++, Python, JavaScript, TypeScript,
Go, Rust, Java, Lua, Shell, JSON, YAML, TOML and Makefiles. A language is a
small text file, not code: see [docs/syntax.md](docs/syntax.md) to add one,
either to ted itself or just for you in `~/.config/ted/syntax/`.

Typing or pasting replaces the selection. Tabs vs. spaces and LF vs. CRLF line
endings are detected from the file.

Copying reaches the system clipboard even over SSH: ted sends the text to the
terminal with OSC 52 (supported by kitty, WezTerm, iTerm2, Alacritty, foot,
Windows Terminal, tmux with `set-clipboard on`, ...) and also to `wl-copy`,
`xclip`, `xsel` or `pbcopy` when available. `Ctrl+V` reads the system clipboard
through those tools; the terminal's own paste (`Ctrl+Shift+V`) always works.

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
| `src/layout.c` | Lays a line out on screen columns: tabs, wide characters, grapheme clusters (the cursor never lands inside "é" or an emoji sequence), word boundaries. |
| `src/editor.c` | The editor: cursor movement, editing commands, saving, the status bar. Pure logic driven by input events, so it is unit-tested without a terminal; `editor_run` connects it to the real one. |
| `src/syntax.c` | Syntax highlighting engine: reads language descriptions (`runtime/syntax/*.syntax`, compiled in; `~/.config/ted/syntax/`, loaded at start) and splits a line into coloured spans. |
| `src/highlight.c` | Incremental highlighting: caches the comment/string state at each line start and recomputes only from the edited line. |
| `src/search.c` | Find: matches in a flat snapshot of the buffer (reused while the text does not change), smart case including Cyrillic, Greek and Latin-1, whole words. |
| `src/clipboard.c` | System clipboard: OSC 52 and local tools (run with a timeout, never touching the terminal). |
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
