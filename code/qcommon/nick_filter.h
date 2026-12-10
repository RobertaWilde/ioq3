/*
===========================================================================
Nickname filter component (nick_filter)

Self-contained, dependency-free nickname gate used by the login / userinfo
path (see ClientSanitizeName() in code/game/g_client.c).

The component is a pure function over read-only, statically allocated rule
tables: it has no mutable global state, performs no heap allocation and uses
only caller-provided storage. Concurrent calls from many threads are therefore
safe and produce identical results for identical input.

Policy (all enforced by NickFilter_Check()):
  * Strict UTF-8 decoding. Malformed / overlong / surrogate / out-of-range
    sequences are rejected with NICK_VERDICT_INVALID_UTF8.
  * C0/C1 control characters and DEL are rejected with
    NICK_VERDICT_CONTROL_CHAR.
  * Zero-width, invisible and bidirectional-format characters (ZWSP/ZWNJ/
    ZWJ, bidi embeds/overrides/isolates, BOM, Hangul fillers, tag chars, ...)
    are rejected with NICK_VERDICT_INVISIBLE_CHAR.
  * Nicknames longer than NICKFILTER_MAX_NAME_CHARS Unicode codepoints (the
    engine's MAX_NAME_LENGTH) are rejected with NICK_VERDICT_TOO_LONG. Input
    beyond NICKFILTER_MAX_INPUT_BYTES is rejected without scanning.
  * Full-width ASCII (U+FF01..U+FF5E), the ideographic space and common
    Unicode whitespace are folded to half-width ASCII / space.
  * High-frequency homoglyphs (Cyrillic/Greek/Latin-ext look-alikes, leet
    digit/punctuation substitutions and visually similar CJK variants of the
    protected rule characters) are folded to a canonical skeleton.
  * The canonical skeleton is compared, case-insensitively and with
    whitespace trimmed/collapsed, against the fixed protected-name rule set
    (official / administrator / staff handles and their Chinese equivalents).
    A hit is rejected with NICK_VERDICT_IMPERSONATION and the matched rule is
    reported in nick_result_t.matched_rule.

Every rejection is an observable verdict code plus feature flags; callers
must not silently accept a non-NICK_VERDICT_ACCEPT result.

The total size of the static rule tables is bounded by
NICKFILTER_RULE_MEMORY_LIMIT; NickFilter_RuleMemoryBytes() reports the
reserved footprint and a compile-time check in nick_filter.c fails the build
if the cap is exceeded.
===========================================================================
*/

#ifndef NICK_FILTER_H
#define NICK_FILTER_H

#if defined(Q3_VM)
/* The q3lcc QVM toolchain has no host libc headers. Pull in the engine
 * shared header (which selects bg_lib.h and the compiler macros under
 * Q3_VM). Game TUs already include it via g_local.h; its include guard
 * makes the repeated inclusion a no-op. */
#include "q_shared.h"
#else
#include <stddef.h>
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* Aligned with MAX_NAME_LENGTH (32) in code/qcommon/q_shared.h. */
#define NICKFILTER_MAX_NAME_CHARS		32

/* A 32-codepoint name needs at most 4 bytes per codepoint in UTF-8.
 * Longer byte input is rejected immediately as too long. */
#define NICKFILTER_MAX_INPUT_BYTES		(NICKFILTER_MAX_NAME_CHARS * 4)

/* Canonical skeleton never has more bytes than the decoded input (every
 * fold maps one codepoint to one codepoint), plus NUL terminator. */
#define NICKFILTER_SKELETON_CAP			(NICKFILTER_MAX_INPUT_BYTES + 1)

/* Fixed rule-table capacity. These bounds are part of the memory contract. */
#define NICKFILTER_MAX_RULES			40
#define NICKFILTER_RULE_NAME_CAP		40
#define NICKFILTER_MAX_FOLD_ENTRIES	256
#define NICKFILTER_MAX_INVISIBLE		48

/* Hard ceiling for the static rule data (rule strings + fold map + invisible
 * set), in bytes. Enforced at compile time and asserted by the test suite. */
#define NICKFILTER_RULE_MEMORY_LIMIT	8192u

/* Pass this as the length argument to treat the input as NUL-terminated. */
#define NICKFILTER_STRLEN				((size_t)-1)

typedef enum {
	NICK_VERDICT_ACCEPT = 0,		/* passes all checks */
	NICK_VERDICT_EMPTY,				/* NULL/zero-length or only whitespace */
	NICK_VERDICT_TOO_LONG,			/* more than NICKFILTER_MAX_NAME_CHARS */
	NICK_VERDICT_INVALID_UTF8,		/* malformed UTF-8 sequence */
	NICK_VERDICT_CONTROL_CHAR,		/* C0/C1/DEL control character */
	NICK_VERDICT_INVISIBLE_CHAR,	/* zero-width / format / bidi / filler */
	NICK_VERDICT_IMPERSONATION,	/* canonical skeleton hits a protected rule */
	NICK_VERDICT_BAD_ARGUMENT,		/* NULL pointers / impossible buffer state */
	NICK_VERDICT_COUNT
} nick_verdict_t;

/* Feature flags accumulated while scanning the input. */
#define NICK_FLAG_FULLWIDTH		(1u << 0)	/* full-width ASCII / U+3000 used */
#define NICK_FLAG_HOMOGLYPH		(1u << 1)	/* confusable/leet/CJK variant folded */
#define NICK_FLAG_ZERO_WIDTH	(1u << 2)	/* zero-width/invisible character present */
#define NICK_FLAG_CONTROL		(1u << 3)	/* control character present */
#define NICK_FLAG_NON_ASCII		(1u << 4)	/* at least one codepoint > U+007F */
#define NICK_FLAG_WHITESPACE	(1u << 5)	/* non-ASCII whitespace folded */
#define NICK_FLAG_TOO_LONG		(1u << 6)
#define NICK_FLAG_INVALID_UTF8	(1u << 7)
#define NICK_FLAG_COLOR			(1u << 8)	/* engine ^x color escape stripped */

typedef struct {
	int			verdict;					/* nick_verdict_t */
	unsigned int	flags;					/* NICK_FLAG_* bitmask */
	unsigned int	codepoints;				/* decoded codepoints processed */
	unsigned int	input_bytes;			/* input bytes processed */
	unsigned int	skeleton_bytes;			/* length of canonical skeleton */
	char		skeleton[NICKFILTER_SKELETON_CAP];
										/* canonical folded, lower-cased,
										 * whitespace trimmed/collapsed form */
	char		matched_rule[NICKFILTER_RULE_NAME_CAP];
										/* protected rule matched, if any */
} nick_result_t;

/*
 * Judge a nickname.
 *
 * input  : raw UTF-8 nickname; may contain embedded NUL when len is given.
 * len    : byte length, or NICKFILTER_STRLEN for a NUL-terminated string.
 * result : caller-owned storage; fully initialised on return (may be NULL
 *          only when input is also invalid; passing NULL result yields
 *          NICK_VERDICT_BAD_ARGUMENT).
 *
 * Returns the verdict (same value stored in result->verdict). The function
 * never calls abort/exit, never allocates and never writes outside result or
 * the caller-provided output buffers.
 */
nick_verdict_t NickFilter_Check(const char *input, size_t len, nick_result_t *result);

/* Convenience wrapper for ordinary NUL-terminated C strings. */
nick_verdict_t NickFilter_CheckName(const char *name, nick_result_t *result);

/* Returns 1 only when the nickname is accepted. */
int NickFilter_AcceptsName(const char *name);

/*
 * Case-preserving canonicalization (full-width/half-width and homoglyph
 * folding plus whitespace folding, no lower-casing and no policy rejection).
 * Writes at most outSize-1 bytes and always NUL-terminates when outSize > 0.
 * Returns the number of bytes that would have been written excluding the
 * terminating NUL (snprintf semantics), or (size_t)-1 on bad arguments.
 */
size_t NickFilter_Canonicalize(const char *input, size_t len, char *out, size_t outSize);

/* Stable human-readable verdict name for logs / client messages. */
const char *NickFilter_VerdictString(nick_verdict_t verdict);

/* Number of built-in protected rules and their canonical names. */
int NickFilter_RuleCount(void);
const char *NickFilter_RuleName(int index);

/* Reserved byte footprint of the static rule tables (hard-capped by
 * NICKFILTER_RULE_MEMORY_LIMIT). */
unsigned long NickFilter_RuleMemoryBytes(void);

/* Integrity check for the built-in tables: capacity caps, memory ceiling,
 * sorted/unique tables and NUL-terminated rules. Returns 0 when valid,
 * -1 otherwise. Safe to call from any thread. */
int NickFilter_ValidateRules(void);

#ifdef __cplusplus
}
#endif

#endif /* NICK_FILTER_H */
