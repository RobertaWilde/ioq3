/*
 * NickFilter acceptance / robustness / concurrency suite.
 *
 * Build (standalone):
 *   cc -std=c11 -Wall -Wextra -Werror -pthread \
 *     tests/nick_filter_test.c code/qcommon/nick_filter.c \
 *     tests/client_clean_name_baseline.c -o nick_filter_test
 *
 * The suite exits non-zero if any check fails. It is also registered with
 * CTest via tests/CMakeLists.txt (cmake -DBUILD_TESTS=ON).
 */

#define _POSIX_C_SOURCE 200809L

#include "../code/qcommon/nick_filter.h"
#include "client_clean_name_baseline.h"

#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_checks;
static int g_failures;

#define CHECK(cond) do { \
	g_checks++; \
	if (!(cond)) { \
		g_failures++; \
		printf("  FAIL %s:%d: CHECK(%s)\n", __FILE__, __LINE__, #cond); \
	} \
} while (0)

#define CHECK_STR(actual, expected) do { \
	const char *a_ = (actual); \
	const char *e_ = (expected); \
	g_checks++; \
	if (strcmp(a_ ? a_ : "<null>", e_ ? e_ : "<null>") != 0) { \
		g_failures++; \
		printf("  FAIL %s:%d: string mismatch: got '%s' expected '%s'\n", \
			__FILE__, __LINE__, a_ ? a_ : "<null>", e_ ? e_ : "<null>"); \
	} \
} while (0)

static nick_verdict_t CheckStr(const char *name, nick_result_t *r)
{
	return NickFilter_CheckName(name, r);
}

/* Encode a Unicode codepoint as UTF-8 into out; returns byte length. */
static int EncodeUtf8(unsigned int cp, char *out)
{
	unsigned char *o = (unsigned char *)out;

	if (cp < 0x80u) {
		o[0] = (unsigned char)cp;
		return 1;
	}
	if (cp < 0x800u) {
		o[0] = (unsigned char)(0xC0u | (cp >> 6));
		o[1] = (unsigned char)(0x80u | (cp & 0x3Fu));
		return 2;
	}
	if (cp < 0x10000u) {
		o[0] = (unsigned char)(0xE0u | (cp >> 12));
		o[1] = (unsigned char)(0x80u | ((cp >> 6) & 0x3Fu));
		o[2] = (unsigned char)(0x80u | (cp & 0x3Fu));
		return 3;
	}
	o[0] = (unsigned char)(0xF0u | (cp >> 18));
	o[1] = (unsigned char)(0x80u | ((cp >> 12) & 0x3Fu));
	o[2] = (unsigned char)(0x80u | ((cp >> 6) & 0x3Fu));
	o[3] = (unsigned char)(0x80u | (cp & 0x3Fu));
	return 4;
}

static void TestTablesAndMemory(void)
{
	unsigned long mem;
	int count;
	int i;

	printf("TestTablesAndMemory\n");
	CHECK(NickFilter_ValidateRules() == 0);

	mem = NickFilter_RuleMemoryBytes();
	printf("  rule table footprint: %lu bytes (hard limit %u)\n", mem,
		(unsigned)NICKFILTER_RULE_MEMORY_LIMIT);
	CHECK(mem > 0);
	CHECK(mem <= NICKFILTER_RULE_MEMORY_LIMIT);
	CHECK(NICKFILTER_RULE_MEMORY_LIMIT <= 16384u); /* genuine hard cap */

	count = NickFilter_RuleCount();
	CHECK(count >= 20);
	CHECK(count <= NICKFILTER_MAX_RULES);
	for (i = 0; i < count; i++) {
		const char *rule = NickFilter_RuleName(i);
		CHECK(rule != NULL);
		CHECK(rule[0] != '\0');
		CHECK(strlen(rule) < NICKFILTER_RULE_NAME_CAP);
	}
	CHECK(NickFilter_RuleName(count) == NULL);
	CHECK(NickFilter_RuleName(-1) == NULL);
}

static void TestFullWidthHalfWidth(void)
{
	nick_result_t r;

	printf("TestFullWidthHalfWidth\n");

	CHECK(CheckStr("Fox", &r) == NICK_VERDICT_ACCEPT);
	CHECK((r.flags & NICK_FLAG_NON_ASCII) == 0);
	CHECK_STR(r.skeleton, "fox");

	/* Full-width "Fox" normalizes to the same skeleton. */
	CHECK(CheckStr("\uFF26\uFF4F\uFF58", &r) == NICK_VERDICT_ACCEPT);
	CHECK((r.flags & NICK_FLAG_FULLWIDTH) != 0);
	CHECK_STR(r.skeleton, "fox");

	/* Full-width attacks are judged exactly like their half-width forms. */
	CHECK(CheckStr("admin", &r) == NICK_VERDICT_IMPERSONATION);
	CHECK_STR(r.matched_rule, "admin");
	CHECK(CheckStr("\uFF41\uFF44\uFF4D\uFF49\uFF4E", &r) ==
		NICK_VERDICT_IMPERSONATION); /* ａｄｍｉｎ */
	CHECK((r.flags & NICK_FLAG_FULLWIDTH) != 0);
	CHECK_STR(r.skeleton, "admin");
	CHECK_STR(r.matched_rule, "admin");

	CHECK(CheckStr("ADMIN", &r) == NICK_VERDICT_IMPERSONATION);
	CHECK(CheckStr("\uFF21\uFF24\uFF2D\uFF29\uFF2E", &r) ==
		NICK_VERDICT_IMPERSONATION); /* ＡＤＭＩＮ */
	CHECK_STR(r.skeleton, "admin");

	CHECK(CheckStr("gm", &r) == NICK_VERDICT_IMPERSONATION);
	CHECK(CheckStr("\uFF27\uFF2D", &r) == NICK_VERDICT_IMPERSONATION); /* ＧＭ */
	CHECK_STR(r.matched_rule, "gm");

	CHECK(CheckStr("root", &r) == NICK_VERDICT_IMPERSONATION);
	CHECK(CheckStr("\uFF52\uFF4F\uFF4F\uFF54", &r) ==
		NICK_VERDICT_IMPERSONATION); /* Ｒｏｏｔ */
	CHECK_STR(r.matched_rule, "root");

	CHECK(CheckStr("ops", &r) == NICK_VERDICT_IMPERSONATION);
	CHECK(CheckStr("\uFF4F\uFF50\uFF53", &r) == NICK_VERDICT_IMPERSONATION);

	/* Full-width digits and '@' must pass through the leet fold stage. */
	CHECK(CheckStr("\uFF20\uFF44\uFF4D\uFF49\uFF4E", &r) ==
		NICK_VERDICT_IMPERSONATION); /* ＠ｄｍｉｎ */
	CHECK_STR(r.skeleton, "admin");
	CHECK(CheckStr("\uFF52\uFF10\uFF10\uFF54", &r) ==
		NICK_VERDICT_IMPERSONATION); /* ｒ００ｔ */
	CHECK_STR(r.skeleton, "root");

	/* Ideographic full-width space is trimmed like ASCII leading space. */
	CHECK(CheckStr("\u3000\u7BA1\u7406\u5458", &r) ==
		NICK_VERDICT_IMPERSONATION); /* 　管理员 */
	CHECK_STR(r.matched_rule, "\u7BA1\u7406\u5458");

	/* Benign full-width nickname stays accepted. */
	CHECK(CheckStr("\uFF27\uFF41\uFF4D\uFF45\uFF52", &r) ==
		NICK_VERDICT_ACCEPT); /* Ｇａｍｅｒ */
	CHECK_STR(r.skeleton, "gamer");
}

static void TestHomoglyphs(void)
{
	nick_result_t r;

	printf("TestHomoglyphs\n");

	/* Classic Cyrillic look-alike prefix: Cyrillic А (U+0410) + "dmin". */
	CHECK(CheckStr("\u0410dmin", &r) == NICK_VERDICT_IMPERSONATION);
	CHECK((r.flags & NICK_FLAG_HOMOGLYPH) != 0);
	CHECK((r.flags & NICK_FLAG_NON_ASCII) != 0);
	CHECK_STR(r.skeleton, "admin");
	CHECK_STR(r.matched_rule, "admin");

	/* Fully Cyrillic spelling of admin: а д м і н. */
	CHECK(CheckStr("\u0430\u0434\u043C\u0456\u043D", &r) ==
		NICK_VERDICT_IMPERSONATION);
	CHECK_STR(r.skeleton, "admin");

	/* Latin R + Greek omicron omicron + Latin t -> root. */
	CHECK(CheckStr("R\u03BF\u03BFt", &r) == NICK_VERDICT_IMPERSONATION);
	CHECK_STR(r.skeleton, "root");

	/* Case variation must not evade. */
	CHECK(CheckStr("Admin", &r) == NICK_VERDICT_IMPERSONATION);
	CHECK(CheckStr("AdMiN", &r) == NICK_VERDICT_IMPERSONATION);

	/* Leet / digit substitutions. */
	CHECK(CheckStr("adm1n", &r) == NICK_VERDICT_IMPERSONATION);
	CHECK((r.flags & NICK_FLAG_HOMOGLYPH) != 0);
	CHECK_STR(r.skeleton, "admin");
	CHECK(CheckStr("r00t", &r) == NICK_VERDICT_IMPERSONATION);
	CHECK_STR(r.skeleton, "root");
	CHECK(CheckStr("0ps", &r) == NICK_VERDICT_IMPERSONATION);
	CHECK_STR(r.skeleton, "ops");
	CHECK(CheckStr("@dmin", &r) == NICK_VERDICT_IMPERSONATION);

	/* Engine color escapes are stripped before rule matching. */
	CHECK(CheckStr("^1admin", &r) == NICK_VERDICT_IMPERSONATION);
	CHECK((r.flags & NICK_FLAG_COLOR) != 0);
	CHECK_STR(r.skeleton, "admin");
	CHECK(CheckStr("^0Admin", &r) == NICK_VERDICT_IMPERSONATION);
	CHECK_STR(r.skeleton, "admin");
	CHECK(CheckStr("^1Fox", &r) == NICK_VERDICT_ACCEPT);
	CHECK_STR(r.skeleton, "fox");

	/* CJK near-shape substitutions of protected Chinese rules. */
	CHECK(CheckStr("\u83C5\u7406\u5458", &r) == NICK_VERDICT_IMPERSONATION);
	/* 菅理员 (菅 U+83C5 looks like 管 U+7BA1) */
	CHECK_STR(r.skeleton, "\u7BA1\u7406\u5458");
	CHECK_STR(r.matched_rule, "\u7BA1\u7406\u5458");

	CHECK(CheckStr("\u7BA1\u57CB\u5458", &r) == NICK_VERDICT_IMPERSONATION);
	/* 管埋员 (埋 U+57CB vs 理 U+7406) */
	CHECK_STR(r.skeleton, "\u7BA1\u7406\u5458");

	CHECK(CheckStr("\u5BAB\u65B9", &r) == NICK_VERDICT_IMPERSONATION);
	/* 宫方 (宫 U+5BAB vs 官 U+5B98) */
	CHECK_STR(r.matched_rule, "\u5B98\u65B9");

	CHECK(CheckStr("\u677F\u4E3B", &r) == NICK_VERDICT_IMPERSONATION);
	/* 板主 (板 U+677F vs 版 U+7248) */
	CHECK_STR(r.matched_rule, "\u7248\u4E3B");

	CHECK(CheckStr("\u683D\u5224", &r) == NICK_VERDICT_IMPERSONATION);
	/* 栽判 (栽 U+683D vs 裁 U+88C1) */
	CHECK_STR(r.matched_rule, "\u88C1\u5224");

	CHECK(CheckStr("\u5BB9\u670D", &r) == NICK_VERDICT_IMPERSONATION);
	/* 容服 (容 U+5BB9 vs 客 U+5BA2) */
	CHECK_STR(r.matched_rule, "\u5BA2\u670D");

	/* Mixed traditional/simplified obfuscation folds to the canonical rule. */
	CHECK(CheckStr("\u7CFB\u7D71\u7BA1\u7406\u54E1", &r) ==
		NICK_VERDICT_IMPERSONATION); /* 系統管理員 */
	CHECK_STR(r.matched_rule, "\u7CFB\u7EDF\u7BA1\u7406\u5458");

	/* Fully traditional "運營" canonicalizes to the simplified rule. */
	CHECK(CheckStr("\u904B\u71DF", &r) == NICK_VERDICT_IMPERSONATION);
	CHECK_STR(r.matched_rule, "\u8FD0\u8425"); /* 运营 */

	/* A homoglyph-laden but non-protected name must still be accepted:
	 * Cyrillic "Москва" folds to "mockba", no rule collision. */
	CHECK(CheckStr("\u041C\u043E\u0441\u043A\u0432\u0430", &r) ==
		NICK_VERDICT_ACCEPT);
	CHECK((r.flags & NICK_FLAG_HOMOGLYPH) != 0);
	CHECK_STR(r.skeleton, "mockba");

	/* Substring look-alikes must not be exact-matched (precision). */
	CHECK(CheckStr("adminfan", &r) == NICK_VERDICT_ACCEPT);
	CHECK(CheckStr("myadmin", &r) == NICK_VERDICT_ACCEPT);
	CHECK(CheckStr("AdminBot", &r) == NICK_VERDICT_ACCEPT);
	CHECK(CheckStr("rootkit", &r) == NICK_VERDICT_ACCEPT);
	CHECK(CheckStr("modder", &r) == NICK_VERDICT_ACCEPT);
	CHECK(CheckStr("player1", &r) == NICK_VERDICT_ACCEPT);
}

static const unsigned int kInvisibleCodepoints[] = {
	0x00ADu, 0x115Fu, 0x1160u, 0x180Eu, 0x3164u,
	0x200Bu, 0x200Cu, 0x200Du, 0x200Eu, 0x200Fu,
	0x2028u, 0x2029u, 0x202Au, 0x202Bu, 0x202Cu,
	0x202Du, 0x202Eu, 0x2060u, 0x2061u, 0x2062u,
	0x2063u, 0x2064u, 0x2066u, 0x2067u, 0x2068u,
	0x2069u, 0xFEFFu, 0xFFA0u, 0xFFF9u, 0xFFFAu, 0xFFFBu,
	0xE0001u, 0xE0021u, 0xE007Fu
};

static void TestZeroWidth(void)
{
	nick_result_t r;
	char buf[32];
	int i;

	printf("TestZeroWidth\n");

	CHECK(CheckStr("adm\u200Bin", &r) == NICK_VERDICT_INVISIBLE_CHAR);
	CHECK((r.flags & NICK_FLAG_ZERO_WIDTH) != 0);

	CHECK(CheckStr("admin\u200B", &r) == NICK_VERDICT_INVISIBLE_CHAR);
	CHECK(CheckStr("\uFEFFadmin", &r) == NICK_VERDICT_INVISIBLE_CHAR);
	CHECK(CheckStr("a\u202Eb", &r) == NICK_VERDICT_INVISIBLE_CHAR);
	CHECK(CheckStr("a\u200C\u200Db", &r) == NICK_VERDICT_INVISIBLE_CHAR);

	/* Every listed invisible/format codepoint embedded between letters must
	 * be rejected observably. */
	for (i = 0; i < (int)(sizeof(kInvisibleCodepoints) /
			sizeof(kInvisibleCodepoints[0])); i++) {
		int n = EncodeUtf8(kInvisibleCodepoints[i], buf + 1);
		buf[0] = 'a';
		buf[1 + n] = 'b';
		buf[2 + n] = '\0';
		CHECK(NickFilter_Check(buf, (size_t)(2 + n), &r) ==
			NICK_VERDICT_INVISIBLE_CHAR);
		CHECK((r.flags & NICK_FLAG_ZERO_WIDTH) != 0);
	}
}

static void TestControlChars(void)
{
	nick_result_t r;
	unsigned char buf[8];
	int c;

	printf("TestControlChars\n");

	/* Every C0 control byte, including embedded NUL via explicit length. */
	for (c = 0; c < 0x20; c++) {
		buf[0] = 'a';
		buf[1] = (unsigned char)c;
		buf[2] = 'b';
		CHECK(NickFilter_Check((const char *)buf, 3, &r) ==
			NICK_VERDICT_CONTROL_CHAR);
		CHECK((r.flags & NICK_FLAG_CONTROL) != 0);
	}

	/* DEL. */
	buf[0] = 'a';
	buf[1] = 0x7F;
	buf[2] = 'b';
	CHECK(NickFilter_Check((const char *)buf, 3, &r) ==
		NICK_VERDICT_CONTROL_CHAR);

	/* Every C1 control as valid 2-byte UTF-8 (U+0080..U+009F). */
	for (c = 0x80; c <= 0x9F; c++) {
		buf[0] = 'a';
		buf[1] = (unsigned char)(0xC0u | (c >> 6));
		buf[2] = (unsigned char)(0x80u | (c & 0x3Fu));
		buf[3] = 'b';
		CHECK(NickFilter_Check((const char *)buf, 4, &r) ==
			NICK_VERDICT_CONTROL_CHAR);
	}

	/* ANSI escape sequence commonly used in terminal-based attacks. */
	CHECK(CheckStr("\x1B[31madmin\x1B[0m", &r) == NICK_VERDICT_CONTROL_CHAR);
}

static void TestOverlong(void)
{
	nick_result_t r;
	char ascii[64];
	char cjk[160];
	int i;

	printf("TestOverlong\n");

	memset(ascii, 'a', sizeof(ascii));
	ascii[32] = '\0';
	CHECK(CheckStr(ascii, &r) == NICK_VERDICT_ACCEPT); /* exactly 32 */
	CHECK(r.codepoints == 32);

	ascii[32] = 'a';
	ascii[33] = '\0';
	CHECK(CheckStr(ascii, &r) == NICK_VERDICT_TOO_LONG); /* 33 */
	CHECK((r.flags & NICK_FLAG_TOO_LONG) != 0);

	memset(ascii, 'x', 60);
	ascii[60] = '\0';
	CHECK(CheckStr(ascii, &r) == NICK_VERDICT_TOO_LONG); /* 60 ASCII */

	/* 32 CJK codepoints (96 bytes) is the boundary and is accepted. */
	for (i = 0; i < 32; i++) {
		cjk[i * 3 + 0] = (char)0xE4; /* U+4E00 一 */
		cjk[i * 3 + 1] = (char)0xB8;
		cjk[i * 3 + 2] = (char)0x80;
	}
	cjk[32 * 3] = '\0';
	CHECK(CheckStr(cjk, &r) == NICK_VERDICT_ACCEPT);
	CHECK(r.codepoints == 32);

	/* 33 CJK codepoints (99 bytes, inside the 128-byte window). */
	for (i = 0; i < 33; i++) {
		cjk[i * 3 + 0] = (char)0xE4;
		cjk[i * 3 + 1] = (char)0xB8;
		cjk[i * 3 + 2] = (char)0x80;
	}
	cjk[33 * 3] = '\0';
	CHECK(CheckStr(cjk, &r) == NICK_VERDICT_TOO_LONG);

	/* Input beyond the hard byte window is rejected without scanning. */
	{
		char big[200];
		memset(big, 'z', sizeof(big));
		CHECK(NickFilter_Check(big, 200, &r) == NICK_VERDICT_TOO_LONG);
	}
}

static void TestInvalidUtf8(void)
{
	nick_result_t r;

	printf("TestInvalidUtf8\n");

	{
		struct bad_case { const unsigned char *bytes; size_t len; };
		static const unsigned char c1[] = { 0xFF };
		static const unsigned char c2[] = { 0x80 };
		static const unsigned char c3[] = { 0xBF };
		static const unsigned char c4[] = { 0xC0, 0x80 };
		static const unsigned char c5[] = { 0xC1, 0xBF };
		static const unsigned char c6[] = { 0xC3 };
		static const unsigned char c7[] = { 0xE0, 0x80, 0x80 };
		static const unsigned char c8[] = { 0xE2, 0x82 };
		static const unsigned char c9[] = { 0xED, 0xA0, 0x80 };
		static const unsigned char c10[] = { 0xED, 0xBF, 0xBF };
		static const unsigned char c11[] = { 0xF0, 0x80, 0x80, 0x80 };
		static const unsigned char c12[] = { 0xF4, 0x90, 0x80, 0x80 };
		static const unsigned char c13[] = { 0xF0, 0x9F, 0x92 };
		static const unsigned char c14[] = { 'o', 'k', 0xFF };
		static const unsigned char c15[] = { 0xE4, 0xB8, 0xAD, 0xFF };
		const struct bad_case cases[] = {
			{ c1, 1 }, { c2, 1 }, { c3, 1 }, { c4, 2 }, { c5, 2 },
			{ c6, 1 }, { c7, 3 }, { c8, 2 }, { c9, 3 }, { c10, 3 },
			{ c11, 4 }, { c12, 4 }, { c13, 3 }, { c14, 3 }, { c15, 4 }
		};
		int i;

		for (i = 0; i < (int)(sizeof(cases) / sizeof(cases[0])); i++) {
			nick_verdict_t v = NickFilter_Check((const char *)cases[i].bytes,
				cases[i].len, &r);
			g_checks++;
			if (v != NICK_VERDICT_INVALID_UTF8) {
				g_failures++;
				printf("  FAIL %s:%d: bad utf8 case %d returned %d (%s)\n",
					__FILE__, __LINE__, i, (int)v,
					NickFilter_VerdictString(v));
			}
		}
	}

	/* Malformed input must never be classified as accept. */
	CHECK(NickFilter_AcceptsName("\xFF\xFE") == 0);
}

static void TestApiBounds(void)
{
	nick_result_t r;
	char out[64];
	size_t ret;

	printf("TestApiBounds\n");

	CHECK(NickFilter_Check(NULL, 0, &r) == NICK_VERDICT_BAD_ARGUMENT);
	CHECK(NickFilter_Check("x", 1, NULL) == NICK_VERDICT_BAD_ARGUMENT);
	CHECK(NickFilter_CheckName(NULL, &r) == NICK_VERDICT_BAD_ARGUMENT);
	CHECK(NickFilter_Check("", 0, &r) == NICK_VERDICT_EMPTY);
	CHECK(NickFilter_AcceptsName(NULL) == 0);

	/* Canonicalize full-width round trip. */
	ret = NickFilter_Canonicalize("\uFF26\uFF4F\uFF58", NICKFILTER_STRLEN,
		out, sizeof(out));
	CHECK(ret == 3);
	CHECK_STR(out, "Fox");

	/* Snprintf-style bounded output with a too-small buffer. */
	memset(out, 0x7F, sizeof(out));
	ret = NickFilter_Canonicalize("abcdef", 6, out, 3);
	CHECK(ret == 6);
	CHECK(out[0] == 'a' && out[1] == 'b' && out[2] == '\0');

	/* Tiny buffers must always stay NUL-terminated and in bounds. */
	{
		char tiny[2];
		tiny[0] = '?';
		tiny[1] = '?';
		ret = NickFilter_Canonicalize("abcdef", 6, tiny, 1);
		CHECK(ret == 6);
		CHECK(tiny[0] == '\0');
	}
	CHECK(NickFilter_Canonicalize("abc", 3, NULL, 16) == (size_t)-1);
	CHECK(NickFilter_Canonicalize("abc", 3, out, 0) == (size_t)-1);

	/* Verdict strings are stable and non-NULL for the whole enum. */
	{
		int v;
		for (v = 0; v < NICK_VERDICT_COUNT; v++) {
			CHECK(NickFilter_VerdictString((nick_verdict_t)v) != NULL);
		}
		CHECK_STR(NickFilter_VerdictString(NICK_VERDICT_ACCEPT), "accept");
	}
}

/* Deterministic xorshift PRNG for the robustness fuzz pass. */
static uint32_t g_rng_state = 0x12345678u;

static uint32_t RngNext(void)
{
	uint32_t x = g_rng_state;

	x ^= x << 13;
	x ^= x >> 17;
	x ^= x << 5;
	g_rng_state = x;
	return x;
}

static void TestFuzzRobustness(void)
{
	static unsigned char buf[256];
	static char canon[256];
	static char tiny[8];
	int iteration;

	printf("TestFuzzRobustness (50000 random adversarial byte strings)\n");

	for (iteration = 0; iteration < 50000; iteration++) {
		size_t len = (size_t)(RngNext() % 97);
		size_t i;
		nick_result_t r;
		nick_verdict_t v;

		for (i = 0; i < len; i++) {
			uint32_t roll = RngNext() % 100;
			if (roll < 40) {
				buf[i] = (unsigned char)(RngNext() & 0xFFu); /* fully random */
			} else if (roll < 60) {
				buf[i] = (unsigned char)(0x80u + (RngNext() % 0x40)); /* continuation */
			} else if (roll < 75) {
				buf[i] = (unsigned char)(0xC0u + (RngNext() % 0x38)); /* leads */
			} else if (roll < 88) {
				buf[i] = (unsigned char)(RngNext() % 0x20); /* C0 controls */
			} else {
				buf[i] = (unsigned char)("abcAdmin012\uFF01\u200B"[
					RngNext() % (sizeof("abcAdmin012\uFF01\u200B") - 1)]);
			}
		}

		v = NickFilter_Check((const char *)buf, len, &r);
		CHECK((int)v >= 0 && (int)v < NICK_VERDICT_COUNT);
		CHECK(r.verdict == (int)v);
		CHECK(r.skeleton[NICKFILTER_SKELETON_CAP - 1] == 0 ||
			memchr(r.skeleton, 0, sizeof(r.skeleton)) != NULL);
		CHECK(r.skeleton_bytes < NICKFILTER_SKELETON_CAP);

		/* Canonicalization must also survive every random input and bounded
		 * output buffer without overruns (ASan/UBSan enforce this too). */
		(void)NickFilter_Canonicalize((const char *)buf, len, canon,
			sizeof(canon));
		(void)NickFilter_Canonicalize((const char *)buf, len, tiny,
			sizeof(tiny));
		CHECK(tiny[sizeof(tiny) - 1] == '\0' ||
			memchr(tiny, 0, sizeof(tiny)) != NULL);
	}
}

/* ------------------------------------------------------------------ */
/* Login-flow pipeline simulation (mirrors ClientSanitizeName in       */
/* code/game/g_client.c: filter gate -> legacy color-aware cleaner).   */
/* ------------------------------------------------------------------ */

static void LoginSanitize(const char *raw, char *netname, int netname_size)
{
	nick_result_t r;
	nick_verdict_t verdict = NickFilter_CheckName(raw, &r);

	if (verdict != NICK_VERDICT_ACCEPT) {
		/* Real integration emits G_LogPrintf + a client "print" command and
		 * forces the engine's neutral placeholder so the spoofed name can
		 * never reach netname / rankings. */
		BaselineClientCleanName("UnnamedPlayer", netname, netname_size);
		return;
	}
	BaselineClientCleanName(raw, netname, netname_size);
}

static void TestLoginPipeline(void)
{
	char netname[36]; /* matches gclient_t.pers.netname[MAX_NETNAME] */
	const char *attacks[] = {
		"admin",
		"ＡＤＭＩＮ",
		"\uFF41\uFF44\uFF4D\uFF49\uFF4E",
		"\u0410dmin",
		"adm\u200bin",
		"bad\x01name",
		"^1admin",
		"\u83C5\u7406\u5458",
		"r00t",
		"",
		"   ",
		NULL
	};
	const char *benign[] = {
		"Fox",
		"Player One",
		"^1Red",
		"^0Evil",
		"\u5C0F\u660E", /* 小明 */
		"xXx_1337",
		NULL
	};
	int i;

	printf("TestLoginPipeline\n");

	for (i = 0; attacks[i] != NULL; i++) {
		LoginSanitize(attacks[i], netname, sizeof(netname));
		CHECK_STR(netname, "UnnamedPlayer");
		CHECK(strlen(netname) < sizeof(netname));
	}

	for (i = 0; benign[i] != NULL; i++) {
		char expected[36];
		LoginSanitize(benign[i], netname, sizeof(netname));
		BaselineClientCleanName(benign[i], expected, sizeof(expected));
		CHECK_STR(netname, expected);
		CHECK(strlen(netname) < sizeof(netname));
	}

	/* A very long raw userinfo name is rejected by the gate and never fed
	 * to the byte-wise cleaner with an oversized assumption. */
	{
		char huge[1100];
		memset(huge, 'q', sizeof(huge) - 1);
		huge[sizeof(huge) - 1] = '\0';
		LoginSanitize(huge, netname, sizeof(netname));
		CHECK_STR(netname, "UnnamedPlayer");
	}
}

/* ------------------------------------------------------------------ */
/* 1000-thread concurrency / determinism                               */
/* ------------------------------------------------------------------ */

typedef struct {
	const char *text;
	nick_result_t expected;
} concurrency_item_t;

static concurrency_item_t g_corpus[64];
static int g_corpus_count;
static pthread_barrier_t g_barrier;

#define CONCURRENT_THREADS	1000
#define CONCURRENT_ROUNDS	32

typedef struct {
	int thread_id;
	int failures;
} worker_arg_t;

static void *ConcurrencyWorker(void *arg)
{
	worker_arg_t *wa = (worker_arg_t *)arg;
	nick_result_t r;
	int round;
	int i;

	(void)pthread_barrier_wait(&g_barrier);

	for (round = 0; round < CONCURRENT_ROUNDS; round++) {
		for (i = 0; i < g_corpus_count; i++) {
			const concurrency_item_t *item = &g_corpus[i];
			nick_verdict_t v = NickFilter_CheckName(item->text, &r);

			if ((int)v != item->expected.verdict ||
				r.flags != item->expected.flags ||
				r.codepoints != item->expected.codepoints ||
				r.skeleton_bytes != item->expected.skeleton_bytes ||
				strcmp(r.skeleton, item->expected.skeleton) != 0 ||
				strcmp(r.matched_rule, item->expected.matched_rule) != 0) {
				wa->failures++;
				if (wa->failures <= 3) {
					printf("  thread %d mismatch on corpus[%d] round %d: "
						"got v=%d flags=0x%x skel='%s' rule='%s'\n",
						wa->thread_id, i, round, (int)v, r.flags,
						r.skeleton, r.matched_rule);
				}
			}
		}
	}
	return NULL;
}

static void TestConcurrency1000(void)
{
	static const char *texts[] = {
		"Fox", "admin", "ADMIN", "Admin", "root", "gm", "ops", "mod",
		"staff", "official", "support", "administrator", "game master",
		"Ｆｏｘ", "\uFF41\uFF44\uFF4D\uFF49\uFF4E", "\uFF27\uFF2D",
		"\uFF52\uFF10\uFF10\uFF54", "\uFF20\uFF44\uFF4D\uFF49\uFF4E",
		"\u0410dmin", "\u0430\u0434\u043C\u0456\u043D", "R\u03BF\u03BFt",
		"adm1n", "r00t", "0ps", "@dmin", "^1admin", "^1Fox",
		"adm\u200Bin", "admin\u200B", "\uFEFFadmin", "a\u202Eb",
		"a\x01b", "\x7F", "bad\xFFutf8",
		"\u7BA1\u7406\u5458", "\u83C5\u7406\u5458", "\u7BA1\u57CB\u5458",
		"\u5BAB\u65B9", "\u677F\u4E3B", "\u683D\u5224", "\u5BB9\u670D",
		"\u7CFB\u7D71\u7BA1\u7406\u54E1", "\u041C\u043E\u0441\u043A\u0432\u0430",
		"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa",
		"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa",
		"player one", "小明", "xXx_1337", "adminfan", NULL
	};
	pthread_t threads[CONCURRENT_THREADS];
	worker_arg_t args[CONCURRENT_THREADS];
	int i;
	int total_failures = 0;

	printf("TestConcurrency1000 (%d threads x %d rounds x %d inputs)\n",
		CONCURRENT_THREADS, CONCURRENT_ROUNDS,
		(int)(sizeof(texts) / sizeof(texts[0]) - 1));

	g_corpus_count = 0;
	for (i = 0; texts[i] != NULL; i++) {
		g_corpus[g_corpus_count].text = texts[i];
		NickFilter_CheckName(texts[i], &g_corpus[g_corpus_count].expected);
		g_corpus_count++;
	}

	CHECK(pthread_barrier_init(&g_barrier, NULL, CONCURRENT_THREADS) == 0);

	for (i = 0; i < CONCURRENT_THREADS; i++) {
		args[i].thread_id = i;
		args[i].failures = 0;
		CHECK(pthread_create(&threads[i], NULL, ConcurrencyWorker,
			&args[i]) == 0);
	}
	for (i = 0; i < CONCURRENT_THREADS; i++) {
		void *ret = NULL;
		CHECK(pthread_join(threads[i], &ret) == 0);
		total_failures += args[i].failures;
	}
	(void)pthread_barrier_destroy(&g_barrier);

	CHECK(total_failures == 0);
	printf("  concurrent judgments completed, mismatches=%d\n",
		total_failures);
}

int main(void)
{
	printf("NickFilter test suite\n");
	printf("header limits: max_chars=%d max_input_bytes=%d skeleton_cap=%d "
		"rule_limit=%u\n", NICKFILTER_MAX_NAME_CHARS,
		NICKFILTER_MAX_INPUT_BYTES, NICKFILTER_SKELETON_CAP,
		(unsigned)NICKFILTER_RULE_MEMORY_LIMIT);

	TestTablesAndMemory();
	TestFullWidthHalfWidth();
	TestHomoglyphs();
	TestZeroWidth();
	TestControlChars();
	TestOverlong();
	TestInvalidUtf8();
	TestApiBounds();
	TestFuzzRobustness();
	TestLoginPipeline();
	TestConcurrency1000();

	printf("\n%d checks, %d failures\n", g_checks, g_failures);
	if (g_failures != 0) {
		printf("NICKFILTER TESTS FAILED\n");
		return 1;
	}
	printf("ALL NICKFILTER TESTS PASSED\n");
	return 0;
}
