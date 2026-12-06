#!/usr/bin/env bash
#
# run_tests.sh -- build the standalone DCHUNK tool and run the full
# acceptance suite: round-trip, the four required boundary cases
# (corrupt chunk / missing chunk / cross-version field add-remove /
# incomplete last chunk) and the 1 GB random-seek 200 ms gate.
#
# Environment:
#   CC=cc                 compiler (default gcc)
#   DCHUNK_PERF_MB=1024  size of the perf fixture in MiB
#   DCHUNK_SKIP_PERF=1    skip the (slower) multi-hundred-MB perf phase
#
set -euo pipefail

cd "$(dirname "$0")"

CC="${CC:-gcc}"
OUT="${TMPDIR:-/tmp}/dchunk_tool_$$"

echo "== building dchunk_tool =="
"$CC" -std=c99 \
    -Wall -Wextra -Wshadow -Wstrict-prototypes -Wformat=2 \
    -Werror-implicit-function-declaration -O2 \
    -I../../qcommon \
    dchunk_tool.c ../../qcommon/demo_chunk.c \
    -lz -o "$OUT"

echo "== functional + boundary selftest =="
"$OUT" selftest

if [ "${DCHUNK_SKIP_PERF:-0}" != "1" ]; then
    MB="${DCHUNK_PERF_MB:-1024}"
    WORK="$(mktemp -d "${TMPDIR:-/tmp}/dchunk_accept_XXXXXX")"
    trap 'rm -rf "$WORK" "$OUT"' EXIT
    echo "== performance gate: generating ${MB} MiB fixture =="
    "$OUT" gen "$WORK/perf.q3dc" "$MB"
    echo "== performance gate: 200 random seeks (limit 200 ms each) =="
    "$OUT" perf "$WORK/perf.q3dc" 200
else
    rm -f "$OUT"
fi

echo "ALL DCHUNK TESTS PASSED"
