#!/bin/sh
# End-to-end check of `ted FILE` in a real pseudo-terminal: the file is drawn,
# scrolling works, Ctrl+Q quits and the terminal is restored.
# Needs util-linux `script` (Linux).
set -eu

TED=${1:-build/ted}

if ! script --version >/dev/null 2>&1; then
    echo "smoke: util-linux 'script' not found, skipping"
    exit 0
fi

dir=$(mktemp -d "${TMPDIR:-/tmp}/ted-smoke.XXXXXX")
trap 'rm -rf "$dir"' EXIT INT TERM

{
    echo "first line"
    echo "вторая строка"
    echo "漢字 and 😀"
    i=4
    while [ "$i" -le 60 ]; do
        echo "line number $i"
        i=$((i + 1))
    done
} >"$dir/sample.txt"

# run <keys> <file>: prints the raw terminal output; the final screen as text
# (TED_SCREEN_DUMP) is left in $dir/screen.txt.
run() {
    rm -f "$dir/screen.txt"
    {
        sleep 0.5
        printf "$1"
        sleep 0.3
        printf '\021' # Ctrl+Q
        sleep 0.3
    } | TED_SCREEN_DUMP="$dir/screen.txt" TERM=xterm-256color \
        timeout 10 script -qfec "stty rows 12 cols 60; $TED $2" /dev/null
}
screen() { cat "$dir/screen.txt" 2>/dev/null || true; }

ESC=$(printf '\033')
fail=0
check() { # check <output> <expected text> <description>
    if printf '%s' "$1" | grep -qF -- "$2"; then
        echo "ok    $3"
    else
        echo "FAIL  $3"
        fail=1
    fi
}

out=$(run '' "$dir/sample.txt")
check "$(screen)" "  1 first line" "file contents drawn with line numbers"
check "$(screen)" "  2 вторая строка" "UTF-8 text drawn"
check "$(screen)" "  3 漢字 and 😀" "wide characters drawn"
check "$(screen)" "sample.txt  61 lines" "status bar shows the file name"
check "$out" "${ESC}[?1049h" "alternate screen entered"
check "$out" "${ESC}[?1049l" "alternate screen left on exit"

out=$(run "${ESC}[6~${ESC}[6~" "$dir/sample.txt")
check "$(screen | head -n 1)" " 21 line number 21" "PageDown scrolls by a page"
check "$(screen)" "Ln 21-31" "status bar shows the visible lines"

out=$(run '' "$dir/new-file.txt")
check "$(screen)" "[new file]" "missing file opens as a new file"
[ ! -e "$dir/new-file.txt" ] && echo "ok    viewing does not create the file" ||
    { echo "FAIL  viewing created the file"; fail=1; }

if [ "$fail" -ne 0 ]; then
    echo "--- last screen:"
    screen
fi
exit "$fail"
