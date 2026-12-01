# Adding a language to ted

Syntax highlighting in ted is driven by data. A language is a small text file
that lists its comments, strings and keywords; one generic engine highlights
every language from such a file. Adding a language never requires changing C
code.

There are two places for these files:

| Where | When it is read | Use it for |
|---|---|---|
| `runtime/syntax/<name>.syntax` in this repository | compiled into the binary by `make` | languages shipped with ted |
| `~/.config/ted/syntax/<name>.syntax` (or `$XDG_CONFIG_HOME/ted/syntax`, or `$TED_SYNTAX_DIR`) | every start, no rebuild | your own languages, or tweaks of the built-in ones |

A file in your directory whose `name` equals a built-in language replaces it.
If a file has a mistake, ted still starts and shows `file:line: problem` in
the status bar.

## Example

```ini
# Lines starting with # are comments; blank lines are ignored.
name = Rust
files = *.rs
line_comment = //
block_comment = /* */ nested
string = "
string = ' single
keywords = fn let mut if else match loop while for in return struct enum impl
types = i32 i64 u8 usize f64 bool char str String Vec Option Result
constants = true false None Some Ok Err
```

## Keys

Every line is `key = value`. Keys that take lists may be repeated; the values
add up.

| Key | Value | Example |
|---|---|---|
| `name` | language name, shown in the status bar (one word) | `name = Python` |
| `files` | file name patterns (`*`, `?`, `[...]`), matched on the base name | `files = *.py *.pyi SConstruct` |
| `shebang` | interpreters for scripts without an extension: matched against the `#!` line (`#!/usr/bin/env python3.12` matches `python3`) | `shebang = python python3` |
| `line_comment` | comment to the end of the line; option `word`: only at the start of a word (`echo ${#x}` is not a comment) | `line_comment = # word` |
| `block_comment` | opening and closing delimiter; option `nested`: pairs nest | `block_comment = /* */ nested` |
| `string` | opening delimiter, optional closing one (default: the same), options below | `string = """ multiline` |
| `preprocessor` | marker of a directive at the start of a line; the marker and the word after it are highlighted | `preprocessor = #` |
| `keywords` | words highlighted as keywords | `keywords = if else while` |
| `types` | words highlighted as types | `types = int float` |
| `constants` | words highlighted as constants | `constants = true false null` |
| `word_chars` | extra characters allowed in names besides letters, digits and `_` | `word_chars = $` |
| `ignore_case` | `yes` if keywords are case-insensitive (SQL) | `ignore_case = yes` |
| `functions` | `no` to stop highlighting `name(` as a function call (data formats) | `functions = no` |

### String options

| Option | Meaning |
|---|---|
| `escape=X` | escape character; the default is `\` |
| `noescape` | no escape character (shell `'...'`, Go `` `...` ``) |
| `multiline` | the string may continue on the next lines (Python `"""`, JavaScript `` ` ``) |
| `single` | a one-character literal: `'a'`, `'\n'`, `'\u{1F600}'`. If what follows is not one character and a closing quote, it is not a string; this keeps Rust lifetimes such as `'a` from being read as strings |

Rules are tried in this order: preprocessor (at the start of a line), block
comments, line comments, strings in the order they are written, numbers,
words. Write longer delimiters first: `string = """` before `string = "`.

## What gets highlighted

| Kind | Examples |
|---|---|
| comment | `// note`, `/* ... */`, `# note` |
| string | `"text"`, `'c'`, `"""doc"""` |
| number | `42`, `0x1F`, `1e-5`, `3.14f`, `1_000` |
| keyword, type, constant | the words listed in the file |
| preprocessor | `#include`, `#define` |
| function | a name followed by `(` |

## Trying a language

1. Write `~/.config/ted/syntax/mylang.syntax`.
2. Open a matching file: `ted example.mylang`. The language name appears in
   the status bar.
3. To ship it with ted, move the file to `runtime/syntax/` and run `make`;
   `make test` checks that every built-in description parses.
