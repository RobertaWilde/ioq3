#!/usr/bin/env bash
#
# One-click verification for the NickFilter component.
#
# Runs:
#   1. strict warnings build + full functional/concurrency/fuzz suite
#   2. AddressSanitizer + UndefinedBehaviorSanitizer build and run
#   3. ThreadSanitizer build and run (1000 concurrent judgments)
#   4. overhead benchmark vs the legacy ClientCleanName
#   5. CMake configure + CTest (nick_filter_test)
#
# Logs are written to artifacts/verification/. The unit/sanitizer/CTest gates
# are mandatory; the benchmark is recorded as performance evidence.
set -euo pipefail

export PATH="${HOME}/.local/bin:${PATH}"

repo_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
log_dir="${repo_root}/artifacts/verification"
tmp_dir="$(mktemp -d)"
trap 'rm -rf "${tmp_dir}"' EXIT

mkdir -p "${log_dir}"

cc="${CC:-cc}"
common_flags=(-std=c11 -Wall -Wextra -Wshadow -Wstrict-prototypes -Wformat=2
	-Werror -D_POSIX_C_SOURCE=200809L -pthread -I"${repo_root}/code/qcommon")

test_srcs=(
	"${repo_root}/tests/nick_filter_test.c"
	"${repo_root}/code/qcommon/nick_filter.c"
	"${repo_root}/tests/client_clean_name_baseline.c"
)
bench_srcs=(
	"${repo_root}/tests/nick_filter_bench.c"
	"${repo_root}/code/qcommon/nick_filter.c"
	"${repo_root}/tests/client_clean_name_baseline.c"
)

echo "== [1/5] strict unit suite =="
"${cc}" "${common_flags[@]}" "${test_srcs[@]}" -o "${tmp_dir}/nick_filter_test"
"${tmp_dir}/nick_filter_test" 2>&1 | tee "${log_dir}/nick-filter-unit.log"

echo "== [2/5] ASan + UBSan =="
"${cc}" -std=c11 -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer \
	-D_POSIX_C_SOURCE=200809L -pthread -I"${repo_root}/code/qcommon" \
	"${test_srcs[@]}" -o "${tmp_dir}/nick_filter_test_asan"
ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 \
UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1 \
	"${tmp_dir}/nick_filter_test_asan" 2>&1 | tee "${log_dir}/nick-filter-asan.log"

echo "== [3/5] ThreadSanitizer (1000 threads) =="
"${cc}" -std=c11 -g -O1 -fsanitize=thread -fno-omit-frame-pointer \
	-D_POSIX_C_SOURCE=200809L -pthread -I"${repo_root}/code/qcommon" \
	"${test_srcs[@]}" -o "${tmp_dir}/nick_filter_test_tsan"
TSAN_OPTIONS=halt_on_error=1 \
	"${tmp_dir}/nick_filter_test_tsan" 2>&1 | tee "${log_dir}/nick-filter-tsan.log"

echo "== [4/5] overhead benchmark =="
"${cc}" -std=c11 -O2 -Wall -Wextra -Wshadow -Wstrict-prototypes -Wformat=2 \
	-Werror -D_POSIX_C_SOURCE=200809L -pthread -I"${repo_root}/code/qcommon" \
	"${bench_srcs[@]}" -o "${tmp_dir}/nick_filter_bench"
set +e
"${tmp_dir}/nick_filter_bench" --check 2>&1 | tee "${log_dir}/nick-filter-bench.log"
bench_status=${PIPESTATUS[0]}
set -e
echo "benchmark exit status: ${bench_status} (recorded in nick-filter-bench.log)"
if [ "${bench_status}" -ne 0 ]; then
    echo "benchmark --check failed" >&2
    exit "${bench_status}"
fi

echo "== [5/5] CMake + CTest =="
cmake -S "${repo_root}" -B "${repo_root}/build-nick-check" -G Ninja \
	-DCMAKE_BUILD_TYPE=Release -DBUILD_TESTS=ON \
	-DBUILD_CLIENT=OFF -DBUILD_GAME_QVMS=OFF >"${log_dir}/nick-filter-cmake-config.log" 2>&1
cmake --build "${repo_root}/build-nick-check" --target nick_filter_test -j"$(nproc)" \
	>>"${log_dir}/nick-filter-cmake-build.log" 2>&1
ctest --test-dir "${repo_root}/build-nick-check" --output-on-failure \
	2>&1 | tee "${log_dir}/nick-filter-ctest.log"

echo "All NickFilter mandatory checks passed. Logs: ${log_dir}"
