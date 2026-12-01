#!/bin/sh
# End-to-end editing in a real pseudo-terminal: type, save with Ctrl+S, quit
# with Ctrl+Q, then check the file on disk. Also checks that unsaved changes
# are not lost by a single Ctrl+Q.
# Needs util-linux `script` (Linux).
set -eu

TED=${1:-build/ted}

if ! script --version >/dev/null 2>&1; then
    echo "smoke: util-linux 'script' not found, skipping"
    exit 0
fi

dir=$(mktemp -d "${TMPDIR:-/tmp}/ted-smoke.XXXXXX")
trap 'rm -rf "$dir"' EXIT INT TERM

# run <file> <keys...>: each key string is sent after a short pause; the raw
# terminal output is left in $dir/out.raw. Without DISPLAY / WAYLAND_DISPLAY the
# editor never touches the real system clipboard of the machine running the test.
run() {
    file=$1
    shift
    {
        sleep 0.5
        for k in "$@"; do
            printf "$k"
            sleep 0.15
        done
        sleep 0.3
    } | env -u DISPLAY -u WAYLAND_DISPLAY TERM=xterm-256color \
        timeout 10 script -qfec "stty rows 12 cols 70; $TED $file" \
        /dev/null >"$dir/out.raw" || echo "      (ted did not exit by itself)"
}

fail=0
expect_file() { # expect_file <path> <expected content (printf format)> <description>
    if [ -f "$1" ] && [ "$(cat "$1")" = "$(printf "$2")" ]; then
        echo "ok    $3"
    else
        echo "FAIL  $3"
        [ -f "$1" ] && { echo "--- got:"; cat "$1"; echo "---"; }
        fail=1
    fi
}

ESC='\033'
ENTER='\r'
CTRL_S='\023'
CTRL_Q='\021'
CTRL_Z='\032'

# New file: type a small C program with auto-indent, save, quit.
run "$dir/hello.c" \
    '#include <stdio.h>' "$ENTER" "$ENTER" \
    'int main(void) {' "$ENTER" \
    '    puts("привет");' "$ENTER" \
    'return 0;' "$ENTER" \
    '}' "$CTRL_S" "$CTRL_Q"
expect_file "$dir/hello.c" \
    '#include <stdio.h>\n\nint main(void) {\n    puts("привет");\n    return 0;\n    }' \
    "typed text is saved, Enter keeps indentation"

# Edit an existing file: go to the end, undo the last word, save.
printf 'first\nsecond\n' >"$dir/edit.txt"
run "$dir/edit.txt" "${ESC}[1;5F" 'third line' "$CTRL_Z" "$CTRL_S" "$CTRL_Q"
expect_file "$dir/edit.txt" 'first\nsecond\nthird' "Ctrl+End, typing and undo by word"

# Select a word with Ctrl+Shift+Right, cut it, paste it at the end of the line.
printf 'one two\n' >"$dir/clip.txt"
run "$dir/clip.txt" "${ESC}[1;6C" '\030' "${ESC}[F" '\026' "$CTRL_S" "$CTRL_Q"
expect_file "$dir/clip.txt" ' twoone' "select, cut and paste"
if grep -q "$(printf '\033]52;c;b25l')" "$dir/out.raw"; then
    echo "ok    cut text sent to the system clipboard (OSC 52)"
else
    echo "FAIL  cut text sent to the system clipboard (OSC 52)"
    fail=1
fi

# Find: Ctrl+F, type, Enter for the second match, Esc, type over it.
printf 'alpha beta alpha\n' >"$dir/find.txt"
run "$dir/find.txt" '\006' 'alpha' "$ENTER" "$ESC" 'X' "$CTRL_S" "$CTRL_Q"
expect_file "$dir/find.txt" 'alpha beta X' "find the second match and replace it by typing"

# Unsaved changes: the first Ctrl+Q only warns, the second quits without saving.
printf 'keep me\n' >"$dir/guard.txt"
run "$dir/guard.txt" 'XX' "$CTRL_Q" "$CTRL_Q"
if grep -q "Unsaved changes" "$dir/out.raw"; then
    echo "ok    Ctrl+Q with unsaved changes asks first"
else
    echo "FAIL  Ctrl+Q with unsaved changes asks first"
    fail=1
fi
expect_file "$dir/guard.txt" 'keep me' "Ctrl+Q twice quits and discards the changes"

exit "$fail"
