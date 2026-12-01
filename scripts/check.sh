#!/bin/sh
# Run the same checks as CI, cheapest first, stopping at the first failure.
#
#   scripts/check.sh [jobs]      (or: make check)
#
# Used by the pre-push hook (.githooks/pre-push). A check whose tool is missing
# on this machine is skipped with a note; CI still runs it.
set -eu

cd "$(dirname "$0")/.."
jobs=${1:-$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 2)}
CI_CLANG_FORMAT_MAJOR=22

log=$(mktemp "${TMPDIR:-/tmp}/ted-check.XXXXXX")
trap 'rm -f "$log"' EXIT INT TERM

step() {
    name=$1
    shift
    printf '  %-26s' "$name"
    start=$(date +%s)
    if "$@" >"$log" 2>&1; then
        echo "ok ($(($(date +%s) - start))s)"
    else
        echo "FAILED"
        echo
        tail -n 40 "$log" | sed 's/^/    /'
        exit 1
    fi
}

skip() {
    printf '  %-26s skipped: %s\n' "$1" "$2"
}

# Formatting: only with the clang-format major version CI pins, since other
# versions format some constructs differently.
if command -v clang-format >/dev/null 2>&1; then
    major=$(clang-format --version | sed -n 's/.*version \([0-9]*\).*/\1/p')
    if [ "$major" = "$CI_CLANG_FORMAT_MAJOR" ]; then
        step "format" make -s format-check
    else
        skip "format" "clang-format $major installed, CI uses $CI_CLANG_FORMAT_MAJOR"
    fi
else
    skip "format" "clang-format not installed"
fi

step "build (-Werror)" make -s -j"$jobs"
step "unit tests" make -s -j"$jobs" test
step "tests under ASan+UBSan" make -s -j"$jobs" debug-test

if printf 'int x;' | gcc -fanalyzer -x c -c - -o /dev/null >/dev/null 2>&1; then
    step "static analysis" make -s -j"$jobs" analyze CC=gcc
else
    skip "static analysis" "gcc with -fanalyzer not available"
fi

if script --version >/dev/null 2>&1; then
    step "pty smoke test" make -s smoke
else
    skip "pty smoke test" "util-linux 'script' not available"
fi

echo "  all checks passed"
