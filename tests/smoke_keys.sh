#!/bin/sh
# End-to-end check of `ted --keys` in a real pseudo-terminal.
# Types keys, a mouse click and a paste into it, then checks what it printed
# and that the terminal modes were restored on exit.
# Needs util-linux `script` (Linux).
set -eu

TED=${1:-build/ted}

if ! script --version >/dev/null 2>&1; then
    echo "smoke: util-linux 'script' not found, skipping"
    exit 0
fi

ESC=$(printf '\033')

out=$(
    {
        sleep 0.5
        printf 'a'; sleep 0.1
        printf '\033[1;5C'; sleep 0.1                   # Ctrl+Right
        printf '\033'; sleep 0.3                        # lone Esc (timeout path)
        printf '\321\217'; sleep 0.1                    # я
        printf '\033[<0;10;5M'; sleep 0.1               # left click
        printf '\033[200~one\rtwo\033[201~'; sleep 0.1  # bracketed paste
        printf '\021'                                   # Ctrl+Q
        sleep 0.5
    } | timeout 10 script -qfec "$TED --keys" /dev/null
)

fail=0
check() {
    if printf '%s' "$out" | grep -qF -- "$1"; then
        echo "ok    $2"
    else
        echo "FAIL  $2"
        fail=1
    fi
}

check "Ctrl+Right" "Ctrl+Right decoded"
check " Esc " "lone Esc decoded"
check "я" "UTF-8 key decoded"
check "Left press (9,4)" "mouse click decoded"
check '"one\ntwo"' "paste decoded, CR normalised"
check "Ctrl+Q" "Ctrl+Q reaches the program"
check "${ESC}[?2004l" "bracketed paste disabled on exit"
check "${ESC}[?1000l" "mouse disabled on exit"

if [ "$fail" -ne 0 ]; then
    echo "--- output:"
    printf '%s\n' "$out" | cat -v
fi
exit "$fail"
