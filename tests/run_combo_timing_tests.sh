#!/usr/bin/env bash
set -euo pipefail

repo_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
output="/tmp/combo_timing_test_$$"

cc -std=c99 -O2 -Wall -Wextra -Wshadow -Wstrict-prototypes -Wformat=2 \
    -I"${repo_root}/code/game" \
    "${repo_root}/tests/combo_timing_test.c" \
    "${repo_root}/code/game/g_combo.c" \
    -o "${output}"

"${output}"
rm -f "${output}"
