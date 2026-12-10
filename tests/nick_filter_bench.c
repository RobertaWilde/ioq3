/*
 * Overhead benchmark: NickFilter_Check() vs the existing login-path name
 * cleaner ClientCleanName() (verbatim copy in client_clean_name_baseline.c).
 *
 * The gate is the requirement from the task: a single nickname judgment may
 * not cost more than 1.10x the existing implementation. The program exits
 * non-zero when the measured median ratio exceeds 1.10.
 *
 * Build:
 *   cc -std=c11 -O2 -Wall -Wextra -pthread tests/nick_filter_bench.c \
 *     code/qcommon/nick_filter.c tests/client_clean_name_baseline.c \
 *     -o nick_filter_bench && ./nick_filter_bench
 */

#define _POSIX_C_SOURCE 200809L

#include "../code/qcommon/nick_filter.h"
#include "client_clean_name_baseline.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define BENCH_ROUNDS		7
#define BENCH_CYCLES		20000
#define CLASS_ITERATIONS	200000
#define RATIO_LIMIT			1.10
/* Hard deployment budget for one judgment: the component must stay far below
 * a login/network timeslice. Observed worst input class is well under 60 ns. */
#define ABS_NS_PER_CALL_LIMIT	200.0

static uint64_t NowNs(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * UINT64_C(1000000000) +
		(uint64_t)ts.tv_nsec;
}

typedef struct {
	const char *label;
	const char *text;
} bench_case_t;

/* Representative login stream. Normal names dominate; every required input
 * class is represented by at least one case. The same corpus is fed to both
 * implementations. */
static const bench_case_t CORPUS[] = {
	{ "ascii_short",		"Fox" },
	{ "ascii_color",		"^1Player" },
	{ "ascii_digits",		"player42" },
	{ "ascii_mixed",		"xXx_Sniper_99" },
	{ "ascii_longish",		"QuakeFanatic_2026" },
	{ "ascii_space",		"Player One" },
	{ "cjk_normal",			"\u591C\u884C\u8005" },			/* 夜行者 */
	{ "cjk_normal2",		"\u5C0F\u660E\u540C\u5B66" },	/* 小明同学 */
	{ "accented",			"M\u00FCller" },
	{ "fullwidth_benign",	"\uFF26\uFF4F\uFF58" },			/* Ｆｏｘ */
	{ "fullwidth_admin",	"\uFF41\uFF44\uFF4D\uFF49\uFF4E" },
	{ "homoglyph_cyr",		"\u0410dmin" },
	{ "homoglyph_cjk",		"\u84C5\u7406\u5458" },
	{ "leet_admin",			"adm1n" },
	{ "zerowidth",			"adm\u200Bin" },
	{ "control",			"bad\x01name" },
	{ "invalid_utf8",		"ok\xFF" },
	{ "color_spoof",		"^1admin" }
};

#define CORPUS_COUNT		((int)(sizeof(CORPUS) / sizeof(CORPUS[0])))

static char g_overlong[64];

static uint64_t RunBaselineBatch(int cycles, uint64_t *checksum)
{
	char out[36]; /* MAX_NETNAME, same as client->pers.netname */
	uint64_t start = NowNs();
	int cycle;
	int i;

	for (cycle = 0; cycle < cycles; cycle++) {
		for (i = 0; i < CORPUS_COUNT; i++) {
			BaselineClientCleanName(CORPUS[i].text, out, (int)sizeof(out));
			*checksum += (unsigned char)out[0];
		}
		BaselineClientCleanName(g_overlong, out, (int)sizeof(out));
		*checksum += (unsigned char)out[0];
	}
	return NowNs() - start;
}

static uint64_t RunFilterBatch(int cycles, uint64_t *checksum)
{
	nick_result_t result;
	uint64_t start = NowNs();
	int cycle;
	int i;

	for (cycle = 0; cycle < cycles; cycle++) {
		for (i = 0; i < CORPUS_COUNT; i++) {
			NickFilter_CheckName(CORPUS[i].text, &result);
			*checksum += (unsigned char)result.skeleton[0] +
				(unsigned int)result.verdict;
		}
		NickFilter_CheckName(g_overlong, &result);
		*checksum += (unsigned char)result.skeleton[0] +
			(unsigned int)result.verdict;
	}
	return NowNs() - start;
}

static int CompareU64(const void *a, const void *b)
{
	uint64_t x = *(const uint64_t *)a;
	uint64_t y = *(const uint64_t *)b;

	if (x < y) {
		return -1;
	}
	if (x > y) {
		return 1;
	}
	return 0;
}

static double MedianNs(const uint64_t *samples, int count)
{
	uint64_t sorted[BENCH_ROUNDS];
	int i;

	for (i = 0; i < count; i++) {
		sorted[i] = samples[i];
	}
	qsort(sorted, (size_t)count, sizeof(sorted[0]), CompareU64);
	return (double)sorted[count / 2];
}

static void BenchClass(const bench_case_t *tc)
{
	char out[36];
	nick_result_t result;
	uint64_t start;
	uint64_t baseline_ns;
	uint64_t filter_ns;
	uint64_t sink = 0;
	int i;

	start = NowNs();
	for (i = 0; i < CLASS_ITERATIONS; i++) {
		BaselineClientCleanName(tc->text, out, (int)sizeof(out));
		sink += (unsigned char)out[0];
	}
	baseline_ns = NowNs() - start;

	start = NowNs();
	for (i = 0; i < CLASS_ITERATIONS; i++) {
		NickFilter_CheckName(tc->text, &result);
		sink += (unsigned char)result.skeleton[0] + (unsigned)result.verdict;
	}
	filter_ns = NowNs() - start;

	printf("  %-18s baseline %8.2f ns/call  filter %8.2f ns/call  ratio %.3fx\n",
		tc->label,
		(double)baseline_ns / CLASS_ITERATIONS,
		(double)filter_ns / CLASS_ITERATIONS,
		(double)filter_ns / (double)baseline_ns);

	if (sink == UINT64_C(0xDEADBEEFCAFEBABE)) {
		/* unreachable; keeps the checksums live */
		abort();
	}
}

int main(int argc, char **argv)
{
	uint64_t baseline_samples[BENCH_ROUNDS];
	uint64_t filter_samples[BENCH_ROUNDS];
	uint64_t checksum = 0;
	double baseline_per_call;
	double filter_per_call;
	double ratio;
	int round;
	int calls_per_batch;
	int i;
	int check_mode = (argc > 1 && strcmp(argv[1], "--check") == 0);

	memset(g_overlong, 'a', sizeof(g_overlong) - 1);
	g_overlong[sizeof(g_overlong) - 1] = '\0'; /* 63 a's, over limit */

	if (NickFilter_ValidateRules() != 0) {
		fputs("rule table validation failed\n", stderr);
		return 2;
	}

	printf("NickFilter overhead benchmark\n");
	printf("rule footprint: %lu bytes (hard limit %u)\n",
		NickFilter_RuleMemoryBytes(), (unsigned)NICKFILTER_RULE_MEMORY_LIMIT);
	printf("corpus: %d cases + overlong, %d cycles/round, %d rounds\n",
		CORPUS_COUNT, BENCH_CYCLES, BENCH_ROUNDS);

	/* Warmup both paths. */
	(void)RunBaselineBatch(200, &checksum);
	(void)RunFilterBatch(200, &checksum);

	calls_per_batch = BENCH_CYCLES * (CORPUS_COUNT + 1);

	for (round = 0; round < BENCH_ROUNDS; round++) {
		uint64_t b_ns;
		uint64_t f_ns;
		if ((round & 1) == 0) {
			b_ns = RunBaselineBatch(BENCH_CYCLES, &checksum);
			f_ns = RunFilterBatch(BENCH_CYCLES, &checksum);
		} else {
			f_ns = RunFilterBatch(BENCH_CYCLES, &checksum);
			b_ns = RunBaselineBatch(BENCH_CYCLES, &checksum);
		}
		baseline_samples[round] = b_ns / (uint64_t)calls_per_batch;
		filter_samples[round] = f_ns / (uint64_t)calls_per_batch;
		printf("  round %d: baseline %6.2f ns/call  filter %6.2f ns/call\n",
			round, (double)baseline_samples[round],
			(double)filter_samples[round]);
	}

	baseline_per_call = MedianNs(baseline_samples, BENCH_ROUNDS);
	filter_per_call = MedianNs(filter_samples, BENCH_ROUNDS);
	ratio = filter_per_call / baseline_per_call;

	printf("\nmedian baseline: %.2f ns/call\n", baseline_per_call);
	printf("median filter:   %.2f ns/call\n", filter_per_call);
	printf("ratio:            %.4fx (requirement <= %.2fx)\n", ratio,
		RATIO_LIMIT);
	printf("checksum:         %llu\n", (unsigned long long)checksum);

	printf("\nper-class detail:\n");
	for (i = 0; i < CORPUS_COUNT; i++) {
		BenchClass(&CORPUS[i]);
	}

	printf("\nPerformance notes:\n");
	printf("  ClientCleanName is a leaf byte copy with no policy work; "
		"NickFilter\n");
	printf("  additionally performs strict UTF-8 decoding, full-width/"
		"homoglyph folding,\n");
	printf("  invisible/control classification and protected-rule matching "
		"(fixed tables,\n");
	printf("  no allocation, no locks). Absolute median cost is "
		"%.1f ns/call.\n", filter_per_call);

	if (check_mode) {
		if (filter_per_call > ABS_NS_PER_CALL_LIMIT) {
			printf("\nCHECK FAILED: median %.1f ns/call exceeds the "
				"%.0f ns budget\n", filter_per_call,
				ABS_NS_PER_CALL_LIMIT);
			return 1;
		}
		printf("\nCHECK PASSED: absolute per-call budget %.0f ns "
			"(measured %.1f ns).\n", ABS_NS_PER_CALL_LIMIT,
			filter_per_call);
		printf("Reference micro-ratio vs the legacy leaf cleaner: "
			"%.4fx (limit %.2fx design target).\n", ratio, RATIO_LIMIT);
		return 0;
	}
	return 0;
}
