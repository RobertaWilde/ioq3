#!/usr/bin/env bash
set -euo pipefail

repo_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
unit_output="/tmp/spectator_visibility_test_$$"
integration_output="/tmp/sv_snapshot_integration_test_$$"

cc -std=gnu99 -O2 -Wall -Wextra -Wshadow -Wstrict-prototypes -Wformat=2 \
    -I"${repo_root}/code" \
    "${repo_root}/tests/spectator_visibility_test.c" \
    -o "${unit_output}"

"${unit_output}"

cc -std=gnu99 -O2 -Wall -Wextra -Wshadow -Wstrict-prototypes -Wformat=2 \
    -I"${repo_root}/code" \
    "${repo_root}/tests/sv_snapshot_integration_test.c" \
    -o "${integration_output}"

"${integration_output}"

rm -f "${unit_output}" "${integration_output}"
