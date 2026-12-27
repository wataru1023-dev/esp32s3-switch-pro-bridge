#!/bin/sh
set -eu
test_repo_dir=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
test_binary=$(mktemp "${TMPDIR:-/tmp}/switch-hd-rumble.XXXXXX")
trap 'rm -f "$test_binary"' EXIT HUP INT TERM
cd "$test_repo_dir"
"${CC:-cc}" -std=c11 -Wall -Wextra -Werror ${TEST_CFLAGS:-} -I main/rumble \
    tests/test_hd_rumble.c main/rumble/hd_rumble_core.c -lm -o "$test_binary"
"$test_binary"
