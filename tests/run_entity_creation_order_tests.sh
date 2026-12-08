#!/usr/bin/env bash
set -euo pipefail

repo_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
tmp_dir="$(mktemp -d "${TMPDIR:-/tmp}/entity-order-test.XXXXXX")"
trap 'rm -rf "${tmp_dir}"' EXIT
unit_binary="${tmp_dir}/entity_creation_order_test"

cc -std=gnu99 -O2 -Wall -Wextra -Wshadow -Wstrict-prototypes -Wformat=2 \
    -I"${repo_root}/code" \
    "${repo_root}/tests/entity_creation_order_test.c" \
    -o "${unit_binary}"

"${unit_binary}"

cc -std=gnu99 -O2 -fsyntax-only -Wall -Wextra -Wshadow -Wstrict-prototypes -Wformat=2 \
    -I"${repo_root}/code" \
    -I"${repo_root}/code/cgame" \
    -DCGAME \
    "${repo_root}/code/cgame/cg_snapshot.c"

echo "entity creation order runner passed"
