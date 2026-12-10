/*
===========================================================================
Nickname filter component -- implementation

See nick_filter.h for the contract and policy. This file is intentionally
free of engine headers and dynamic allocation so it can be linked into the
game module (including the QVM toolchain) and into standalone test harnesses.

Threading model: all rule data is static const. Every judgment keeps its
state on the caller's stack / in the caller-provided nick_result_t, so the
component is reentrant and safe for concurrent calls with no locks.
===========================================================================
*/

#include "nick_filter.h"

#if !defined(Q3_VM)
#include <string.h>
#endif

/* ------------------------------------------------------------------ */
/* Rule tables                                                        */
/* ------------------------------------------------------------------ */

/* ASCII leet / punctuation substitutions used to disguise protected names
 * (e.g. adm1n -> admin, r00t -> root, @dmin -> admin). Returns 0 when the
 * byte has no substitution. Kept as an explicit switch so the mapping cannot
 * drift like a positional table. */
static unsigned int nf_ascii_fold(unsigned int c)
{
	switch (c) {
	case '0':
		return 'o';
	case '1':
		return 'i';
	case '2':
		return 'z';
	case '3':
		return 'e';
	case '4':
		return 'a';
	case '5':
		return 's';
	case '6':
		return 'g';
	case '7':
		return 't';
	case '8':
		return 'b';
	case '9':
		return 'g';
	case '@':
		return 'a';
	default:
		return 0;
	}
}

/*
 * Non-ASCII confusable / compatibility fold map, sorted by `from` so the
 * lookup is a bounded binary search. Every entry maps one codepoint to one
 * canonical codepoint (targets are lower-case ASCII or canonical CJK).
 * New entries must stay sorted and within NICKFILTER_MAX_FOLD_ENTRIES.
 */
typedef struct {
	unsigned int from;
	unsigned int to;
} nf_fold_entry_t;

static const nf_fold_entry_t NICK_FOLDS[] = {
	/* Latin-1 accented look-alikes */
	{ 0x00C0u, 'a' }, { 0x00C1u, 'a' }, { 0x00C2u, 'a' },
	{ 0x00C3u, 'a' }, { 0x00C4u, 'a' }, { 0x00C5u, 'a' },
	{ 0x00C7u, 'c' }, { 0x00C8u, 'e' }, { 0x00C9u, 'e' },
	{ 0x00CAu, 'e' }, { 0x00CBu, 'e' }, { 0x00CCu, 'i' },
	{ 0x00CDu, 'i' }, { 0x00CEu, 'i' }, { 0x00CFu, 'i' },
	{ 0x00D1u, 'n' }, { 0x00D2u, 'o' }, { 0x00D3u, 'o' },
	{ 0x00D4u, 'o' }, { 0x00D5u, 'o' }, { 0x00D6u, 'o' },
	{ 0x00D8u, 'o' }, { 0x00D9u, 'u' }, { 0x00DAu, 'u' },
	{ 0x00DBu, 'u' }, { 0x00DCu, 'u' }, { 0x00DDu, 'y' },
	{ 0x00E0u, 'a' }, { 0x00E1u, 'a' }, { 0x00E2u, 'a' },
	{ 0x00E3u, 'a' }, { 0x00E4u, 'a' }, { 0x00E5u, 'a' },
	{ 0x00E7u, 'c' }, { 0x00E8u, 'e' }, { 0x00E9u, 'e' },
	{ 0x00EAu, 'e' }, { 0x00EBu, 'e' }, { 0x00ECu, 'i' },
	{ 0x00EDu, 'i' }, { 0x00EEu, 'i' }, { 0x00EFu, 'i' },
	{ 0x00F1u, 'n' }, { 0x00F2u, 'o' }, { 0x00F3u, 'o' },
	{ 0x00F4u, 'o' }, { 0x00F5u, 'o' }, { 0x00F6u, 'o' },
	{ 0x00F8u, 'o' }, { 0x00F9u, 'u' }, { 0x00FAu, 'u' },
	{ 0x00FBu, 'u' }, { 0x00FCu, 'u' }, { 0x00FDu, 'y' },
	{ 0x00FFu, 'y' },
	/* Latin Extended-A */
	{ 0x0100u, 'a' }, { 0x0101u, 'a' }, { 0x0112u, 'e' },
	{ 0x0113u, 'e' }, { 0x011Eu, 'g' }, { 0x011Fu, 'g' },
	{ 0x012Au, 'i' }, { 0x012Bu, 'i' }, { 0x0130u, 'i' },
	{ 0x0131u, 'i' }, { 0x014Cu, 'o' }, { 0x014Du, 'o' },
	{ 0x0158u, 'r' }, { 0x0159u, 'r' }, { 0x015Au, 's' },
	{ 0x015Bu, 's' }, { 0x0160u, 's' }, { 0x0161u, 's' },
	{ 0x016Au, 'u' }, { 0x016Bu, 'u' }, { 0x017Du, 'z' },
	{ 0x017Eu, 'z' },
	/* Greek look-alikes */
	{ 0x0391u, 'a' }, { 0x0392u, 'b' }, { 0x0395u, 'e' },
	{ 0x0396u, 'z' }, { 0x0397u, 'h' }, { 0x0399u, 'i' },
	{ 0x039Au, 'k' }, { 0x039Cu, 'm' }, { 0x039Du, 'n' },
	{ 0x039Fu, 'o' }, { 0x03A1u, 'p' }, { 0x03A3u, 's' },
	{ 0x03A4u, 't' }, { 0x03A5u, 'y' }, { 0x03A7u, 'x' },
	{ 0x03B1u, 'a' }, { 0x03B2u, 'b' }, { 0x03B3u, 'y' },
	{ 0x03B4u, 'd' }, { 0x03B5u, 'e' }, { 0x03B6u, 'z' },
	{ 0x03B7u, 'h' }, { 0x03B9u, 'i' }, { 0x03BAu, 'k' },
	{ 0x03BCu, 'm' }, { 0x03BDu, 'v' }, { 0x03BFu, 'o' },
	{ 0x03C1u, 'p' }, { 0x03C2u, 's' }, { 0x03C3u, 's' },
	{ 0x03C4u, 't' }, { 0x03C5u, 'u' }, { 0x03C7u, 'x' },
	{ 0x03C9u, 'w' },
	/* Cyrillic look-alikes */
	{ 0x0401u, 'e' }, { 0x0406u, 'i' }, { 0x0410u, 'a' },
	{ 0x0411u, 'b' }, { 0x0412u, 'b' }, { 0x0414u, 'd' },
	{ 0x0415u, 'e' }, { 0x0417u, 'z' }, { 0x0418u, 'n' },
	{ 0x041Au, 'k' }, { 0x041Cu, 'm' }, { 0x041Du, 'h' },
	{ 0x041Eu, 'o' }, { 0x0420u, 'p' }, { 0x0421u, 'c' },
	{ 0x0422u, 't' }, { 0x0423u, 'y' }, { 0x0424u, 'f' },
	{ 0x0425u, 'x' }, { 0x0428u, 'w' }, { 0x0430u, 'a' },
	{ 0x0431u, 'b' }, { 0x0432u, 'b' }, { 0x0434u, 'd' },
	{ 0x0435u, 'e' }, { 0x0437u, 'z' }, { 0x043Au, 'k' },
	{ 0x043Cu, 'm' }, { 0x043Du, 'n' }, { 0x043Eu, 'o' },
	{ 0x0440u, 'p' }, { 0x0441u, 'c' }, { 0x0442u, 't' },
	{ 0x0443u, 'y' }, { 0x0444u, 'f' }, { 0x0445u, 'x' },
	{ 0x0448u, 'w' }, { 0x0451u, 'e' }, { 0x0456u, 'i' },
	/* CJK near-shape variants of the characters used by the protected
	 * Chinese rules, plus traditional->simplified canonical folds. */
	{ 0x4EFFu, 0x65B9u }, /* 仿 -> 方 */
	{ 0x4FDAu, 0x7406u }, /* 俚 -> 理 */
	{ 0x500Cu, 0x7BA1u }, /* 倌 -> 管 */
	{ 0x53DBu, 0x5224u }, /* 叛 -> 判 */
	{ 0x54AFu, 0x5BA2u }, /* 咯 -> 客 */
	{ 0x54E1u, 0x5458u }, /* 員 -> 员 */
	{ 0x54E9u, 0x7406u }, /* 哩 -> 理 */
	{ 0x5706u, 0x5458u }, /* 圆 -> 员 */
	{ 0x574Au, 0x65B9u }, /* 坊 -> 方 */
	{ 0x57CBu, 0x7406u }, /* 埋 -> 理 */
	{ 0x59A8u, 0x65B9u }, /* 妨 -> 方 */
	{ 0x5BABu, 0x5B98u }, /* 宫 -> 官 */
	{ 0x5BB9u, 0x5BA2u }, /* 容 -> 客 */
	{ 0x606Au, 0x5BA2u }, /* 恪 -> 客 */
	{ 0x6234u, 0x88C1u }, /* 戴 -> 裁 */
	{ 0x623Fu, 0x65B9u }, /* 房 -> 方 */
	{ 0x6273u, 0x7248u }, /* 扳 -> 版 */
	{ 0x635Fu, 0x5458u }, /* 损 -> 员 */
	{ 0x653Eu, 0x65B9u }, /* 放 -> 方 */
	{ 0x677Fu, 0x7248u }, /* 板 -> 版 */
	{ 0x683Du, 0x88C1u }, /* 栽 -> 裁 */
	{ 0x68FAu, 0x7BA1u }, /* 棺 -> 管 */
	{ 0x6B92u, 0x5458u }, /* 殒 -> 员 */
	{ 0x71DFu, 0x8425u }, /* 營 -> 营 */
	{ 0x7389u, 0x4E3Bu }, /* 玉 -> 主 */
	{ 0x738Bu, 0x4E3Bu }, /* 王 -> 主 */
	{ 0x7D1Au, 0x7EA7u }, /* 級 -> 级 */
	{ 0x7D71u, 0x7EDFu }, /* 統 -> 统 */
	{ 0x83B9u, 0x8425u }, /* 莹 -> 营 */
	{ 0x83C5u, 0x7BA1u }, /* 菅 -> 管 */
	{ 0x8424u, 0x8425u }, /* 萤 -> 营 */
	{ 0x8426u, 0x8425u }, /* 萦 -> 营 */
	{ 0x8F7Du, 0x88C1u }, /* 载 -> 裁 */
	{ 0x8FD4u, 0x7248u }, /* 返 -> 版 */
	{ 0x904Bu, 0x8FD0u }, /* 運 -> 运 */
	{ 0x9632u, 0x65B9u }, /* 防 -> 方 */
	{ 0x9668u, 0x5458u }, /* 陨 -> 员 */
	{ 0x996Du, 0x7248u }, /* 饭 -> 版 */
	{ 0x9CA4u, 0x7406u }  /* 鲤 -> 理 */
};

#define NICK_FOLD_COUNT		((int)(sizeof(NICK_FOLDS) / sizeof(NICK_FOLDS[0])))

/* Zero-width / invisible / bidirectional-format codepoints. Sorted ascending
 * for binary search. The Plane-14 tag range U+E0000..U+E007F is handled by
 * range check in nf_is_invisible(). */
static const unsigned int NICK_INVISIBLE[] = {
	0x00ADu, /* SOFT HYPHEN */
	0x115Fu, /* HANGUL CHOSEONG FILLER */
	0x1160u, /* HANGUL JUNGSEONG FILLER */
	0x180Eu, /* MONGOLIAN VOWEL SEPARATOR */
	0x200Bu, /* ZERO WIDTH SPACE */
	0x200Cu, /* ZERO WIDTH NON-JOINER */
	0x200Du, /* ZERO WIDTH JOINER */
	0x200Eu, /* LEFT-TO-RIGHT MARK */
	0x200Fu, /* RIGHT-TO-LEFT MARK */
	0x2028u, /* LINE SEPARATOR */
	0x2029u, /* PARAGRAPH SEPARATOR */
	0x202Au, /* LEFT-TO-RIGHT EMBEDDING */
	0x202Bu, /* RIGHT-TO-LEFT EMBEDDING */
	0x202Cu, /* POP DIRECTIONAL FORMATTING */
	0x202Du, /* LEFT-TO-RIGHT OVERRIDE */
	0x202Eu, /* RIGHT-TO-LEFT OVERRIDE */
	0x2060u, /* WORD JOINER */
	0x2061u, /* FUNCTION APPLICATION */
	0x2062u, /* INVISIBLE TIMES */
	0x2063u, /* INVISIBLE SEPARATOR */
	0x2064u, /* INVISIBLE PLUS */
	0x2066u, /* LEFT-TO-RIGHT ISOLATE */
	0x2067u, /* RIGHT-TO-LEFT ISOLATE */
	0x2068u, /* FIRST STRONG ISOLATE */
	0x2069u, /* POP DIRECTIONAL ISOLATE */
	0x3164u, /* HANGUL FILLER */
	0xFEFFu, /* ZERO WIDTH NO-BREAK SPACE / BOM */
	0xFFA0u, /* HALFWIDTH HANGUL FILLER */
	0xFFF9u, /* INTERLINEAR ANNOTATION ANCHOR */
	0xFFFAu, /* INTERLINEAR ANNOTATION SEPARATOR */
	0xFFFBu  /* INTERLINEAR ANNOTATION TERMINATOR */
};

#define NICK_INVISIBLE_COUNT	((int)(sizeof(NICK_INVISIBLE) / sizeof(NICK_INVISIBLE[0])))

/*
 * Protected canonical names. Every entry must already be in canonical
 * skeleton form: ASCII lower-cased, single spaces, CJK in the canonical
 * (simplified) codepoints produced by NICK_FOLDS. Matching is exact after the
 * same normalization is applied to the input.
 */
static const char NICK_RULES[][NICKFILTER_RULE_NAME_CAP] = {
	"admin",
	"administrator",
	"administrators",
	"gm",
	"gamemaster",
	"game master",
	"helpdesk",
	"moderator",
	"mod",
	"operator",
	"ops",
	"official",
	"officials",
	"root",
	"staff",
	"support",
	"官方",
	"官方客服",
	"客服",
	"斑竹",
	"管理员",
	"管理員",
	"系统管理员",
	"系統管理員",
	"版主",
	"超级管理员",
	"超管",
	"运营",
	"裁判",
	"運營"
};

#define NICK_RULE_COUNT		((int)(sizeof(NICK_RULES) / sizeof(NICK_RULES[0])))

/* Rules are grouped by the first byte of their canonical UTF-8 skeleton
 * (ASCII lower-case letter or CJK lead byte). The selector below turns rule
 * matching into a small candidate scan instead of a full table scan. */
typedef struct {
	unsigned char first;
	unsigned char start;
	unsigned char count;
} nf_rule_group_t;

static const nf_rule_group_t NICK_RULE_GROUPS[] = {
	{ 'a',	0, 3 },		/* admin, administrator, administrators */
	{ 'g',	3, 3 },		/* gm, gamemaster, game master */
	{ 'h',	6, 1 },		/* helpdesk */
	{ 'm',	7, 2 },		/* moderator, mod */
	{ 'o',	9, 4 },		/* operator, ops, official, officials */
	{ 'r',	13, 1 },	/* root */
	{ 's',	14, 2 },	/* staff, support */
	{ 0xE5,	16, 3 },	/* 官方, 官方客服, 客服 */
	{ 0xE6,	19, 1 },	/* 斑竹 */
	{ 0xE7,	20, 5 },	/* 管理员, 管理員, 系统管理员, 系統管理員, 版主 */
	{ 0xE8,	25, 4 },	/* 超级管理员, 超管, 运营, 裁判 */
	{ 0xE9,	29, 1 }		/* 運營 */
};

#define NICK_RULE_GROUP_COUNT	((int)(sizeof(NICK_RULE_GROUPS) / \
	sizeof(NICK_RULE_GROUPS[0])))

static int nf_rule_group_index(unsigned char first_byte)
{
	switch (first_byte) {
	case 'a':
		return 0;
	case 'g':
		return 1;
	case 'h':
		return 2;
	case 'm':
		return 3;
	case 'o':
		return 4;
	case 'r':
		return 5;
	case 's':
		return 6;
	case 0xE5u:
		return 7;
	case 0xE6u:
		return 8;
	case 0xE7u:
		return 9;
	case 0xE8u:
		return 10;
	case 0xE9u:
		return 11;
	default:
		return -1;
	}
}

/* Compile-time memory contract: the reserved rule tables must fit the hard
 * cap and never exceed their declared capacities. A negative array size is a
 * hard compile error on every C compiler. */
typedef char nf_memory_cap_check[
	(sizeof(NICK_RULES) + sizeof(NICK_FOLDS) + sizeof(NICK_INVISIBLE) +
	 0) <= NICKFILTER_RULE_MEMORY_LIMIT ? 1 : -1];
typedef char nf_rule_cap_check[(NICK_RULE_COUNT <= NICKFILTER_MAX_RULES) ? 1 : -1];
typedef char nf_fold_cap_check[(NICK_FOLD_COUNT <= NICKFILTER_MAX_FOLD_ENTRIES) ? 1 : -1];
typedef char nf_invisible_cap_check[(NICK_INVISIBLE_COUNT <= NICKFILTER_MAX_INVISIBLE) ? 1 : -1];

/* ------------------------------------------------------------------ */
/* UTF-8 decoding / encoding                                          */
/* ------------------------------------------------------------------ */

/* Decode one strict UTF-8 codepoint. Returns 0 and sets the codepoint and
 * used-length outputs on success; returns -1 for any malformed, overlong,
 * surrogate, out-of-range or truncated sequence. */
static int nf_decode_utf8(const unsigned char *s, size_t remain,
	unsigned int *cp_out, size_t *used_out)
{
	unsigned int b0 = s[0];

	if (b0 < 0x80u) {
		*cp_out = b0;
		*used_out = 1;
		return 0;
	}
	if ((b0 & 0xE0u) == 0xC0u) {
		if (b0 < 0xC2u || remain < 2 || (s[1] & 0xC0u) != 0x80u) {
			return -1;
		}
		*cp_out = ((unsigned int)(b0 & 0x1Fu) << 6) |
			(unsigned int)(s[1] & 0x3Fu);
		*used_out = 2;
		return 0;
	}
	if ((b0 & 0xF0u) == 0xE0u) {
		if (remain < 3 || (s[1] & 0xC0u) != 0x80u ||
			(s[2] & 0xC0u) != 0x80u) {
			return -1;
		}
		*cp_out = ((unsigned int)(b0 & 0x0Fu) << 12) |
			((unsigned int)(s[1] & 0x3Fu) << 6) |
			(unsigned int)(s[2] & 0x3Fu);
		if (*cp_out < 0x800u || (*cp_out >= 0xD800u && *cp_out <= 0xDFFFu)) {
			return -1;
		}
		*used_out = 3;
		return 0;
	}
	if ((b0 & 0xF8u) == 0xF0u) {
		if (remain < 4 || (s[1] & 0xC0u) != 0x80u ||
			(s[2] & 0xC0u) != 0x80u || (s[3] & 0xC0u) != 0x80u) {
			return -1;
		}
		*cp_out = ((unsigned int)(b0 & 0x07u) << 18) |
			((unsigned int)(s[1] & 0x3Fu) << 12) |
			((unsigned int)(s[2] & 0x3Fu) << 6) |
			(unsigned int)(s[3] & 0x3Fu);
		if (*cp_out < 0x10000u || *cp_out > 0x10FFFFu) {
			return -1;
		}
		*used_out = 4;
		return 0;
	}
	return -1;
}

/* Append one codepoint as UTF-8, reserving the final NUL in cap. */
static int nf_encode_utf8(unsigned int cp, char *out, size_t cap, size_t *len)
{
	unsigned char *o = (unsigned char *)out;
	size_t n;

	if (cp < 0x80u) {
		n = 1;
		if (*len + n > cap - 1) {
			return -1;
		}
		o[(*len)++] = (unsigned char)cp;
		return 0;
	}
	if (cp < 0x800u) {
		n = 2;
		if (*len + n > cap - 1) {
			return -1;
		}
		o[(*len)++] = (unsigned char)(0xC0u | (cp >> 6));
		o[(*len)++] = (unsigned char)(0x80u | (cp & 0x3Fu));
		return 0;
	}
	if (cp < 0x10000u) {
		n = 3;
		if (*len + n > cap - 1) {
			return -1;
		}
		o[(*len)++] = (unsigned char)(0xE0u | (cp >> 12));
		o[(*len)++] = (unsigned char)(0x80u | ((cp >> 6) & 0x3Fu));
		o[(*len)++] = (unsigned char)(0x80u | (cp & 0x3Fu));
		return 0;
	}
	n = 4;
	if (*len + n > cap - 1) {
		return -1;
	}
	o[(*len)++] = (unsigned char)(0xF0u | (cp >> 18));
	o[(*len)++] = (unsigned char)(0x80u | ((cp >> 12) & 0x3Fu));
	o[(*len)++] = (unsigned char)(0x80u | ((cp >> 6) & 0x3Fu));
	o[(*len)++] = (unsigned char)(0x80u | (cp & 0x3Fu));
	return 0;
}

/* ------------------------------------------------------------------ */
/* Table lookups                                                      */
/* ------------------------------------------------------------------ */

static const nf_fold_entry_t *nf_find_fold(unsigned int cp)
{
	int lo = 0;
	int hi = NICK_FOLD_COUNT;

	while (lo < hi) {
		int mid = lo + (hi - lo) / 2;
		if (NICK_FOLDS[mid].from < cp) {
			lo = mid + 1;
		} else {
			hi = mid;
		}
	}
	if (lo < NICK_FOLD_COUNT && NICK_FOLDS[lo].from == cp) {
		return &NICK_FOLDS[lo];
	}
	return NULL;
}

static int nf_is_invisible(unsigned int cp)
{
	int lo = 0;
	int hi = NICK_INVISIBLE_COUNT;

	if (cp >= 0xE0000u && cp <= 0xE007Fu) {
		return 1; /* Unicode tag characters */
	}
	while (lo < hi) {
		int mid = lo + (hi - lo) / 2;
		if (NICK_INVISIBLE[mid] < cp) {
			lo = mid + 1;
		} else {
			hi = mid;
		}
	}
	return (lo < NICK_INVISIBLE_COUNT && NICK_INVISIBLE[lo] == cp);
}

static int nf_is_space_fold(unsigned int cp)
{
	return cp == 0x00A0u ||
		(cp >= 0x2000u && cp <= 0x200Au) ||
		cp == 0x202Fu || cp == 0x205Fu;
}

#define NF_EV_FULLWIDTH		(1u << 0)
#define NF_EV_HOMOGLYPH		(1u << 1)
#define NF_EV_WHITESPACE	(1u << 2)

/* First normalization stage: algorithmic full-width folding, whitespace
 * folding and the non-ASCII confusable table. ASCII leet substitutions are
 * applied by the caller after this stage so that characters produced by the
 * full-width block (e.g. U+FF10 -> '0') pass through the ASCII fold table.
 * The mapping is 1:1, so output never expands beyond one codepoint. */
static unsigned int nf_map_cp(unsigned int cp, unsigned int *events)
{
	const nf_fold_entry_t *fold;

	*events = 0;

	if (cp >= 0xFF01u && cp <= 0xFF5Eu) {
		*events |= NF_EV_FULLWIDTH;
		return cp - 0xFEE0u; /* full-width ASCII !..~ -> 0x21..0x7E */
	}
	if (cp == 0xFF5Fu) {
		*events |= NF_EV_FULLWIDTH;
		return '(';
	}
	if (cp == 0xFF60u) {
		*events |= NF_EV_FULLWIDTH;
		return ')';
	}
	if (cp == 0x3000u) {
		*events |= NF_EV_FULLWIDTH | NF_EV_WHITESPACE;
		return ' ';
	}
	if (nf_is_space_fold(cp)) {
		*events |= NF_EV_WHITESPACE;
		return ' ';
	}
	if (cp < 0x80u) {
		return cp;
	}
	fold = nf_find_fold(cp);
	if (fold != NULL) {
		*events |= NF_EV_HOMOGLYPH;
		return fold->to;
	}
	return cp;
}

/* Second stage for ASCII results: leet / punctuation fold followed by
 * optional upper-to-lower case folding for the comparison skeleton. */
static unsigned int nf_ascii_stage(unsigned int fc, int lower_case,
	unsigned int *events)
{
	if (fc < 0x80u) {
		unsigned int mapped = nf_ascii_fold(fc);
		if (mapped != 0) {
			*events |= NF_EV_HOMOGLYPH;
			fc = mapped;
		}
		if (lower_case && fc >= 'A' && fc <= 'Z') {
			fc += (unsigned int)('a' - 'A');
		}
	}
	return fc;
}

static void nf_copy_bounded(char *dst, size_t dst_size, const char *src)
{
	size_t i = 0;

	if (dst_size == 0) {
		return;
	}
	while (i + 1 < dst_size && src[i] != '\0') {
		dst[i] = src[i];
		i++;
	}
	dst[i] = '\0';
}

/* Byte-wise equality that also works in the QVM libc subset (which has no
 * memcmp). */
static int nf_bytes_equal(const char *a, const char *b, size_t length)
{
	size_t i;

	for (i = 0; i < length; i++) {
		if (a[i] != b[i]) {
			return 0;
		}
	}
	return 1;
}

/* Exact protected-rule match against a built canonical skeleton. Uses the
 * first-byte groups so the common no-match case costs one switch plus a
 * handful of candidates. Returns the matched rule or NULL. */
static const char *nf_match_rule(const char *skeleton, size_t skeleton_len)
{
	int group_index;

	if (skeleton_len == 0 || skeleton_len >= NICKFILTER_RULE_NAME_CAP) {
		return NULL;
	}
	group_index = nf_rule_group_index((unsigned char)skeleton[0]);
	if (group_index < 0) {
		return NULL;
	}
	{
		const nf_rule_group_t *group = &NICK_RULE_GROUPS[group_index];
		int k;
		for (k = 0; k < group->count; k++) {
			const char *rule = NICK_RULES[group->start + k];
			if (rule[skeleton_len] == '\0' &&
				nf_bytes_equal(rule, skeleton, skeleton_len)) {
				return rule;
			}
		}
	}
	return NULL;
}

/* Tight fast path for pure-ASCII nicknames, which dominate real login
 * traffic. It implements exactly the same policy as the general UTF-8
 * engine (control rejection, ^x color stripping, leet fold, lower-case,
 * whitespace trim/collapse, 32-codepoint limit and rule matching) in one
 * inline-friendly scan. Returns 1 when the input was handled, 0 when it
 * contains a non-ASCII byte and the caller must run the general engine. */
static int nf_check_ascii_fast(const char *input, size_t len,
	nick_result_t *result)
{
	const unsigned char *bytes = (const unsigned char *)input;
	size_t i = 0;
	size_t out_len = 0;
	unsigned int flags = 0;
	unsigned int codepoints = 0;
	int has_control = 0;
	int too_long = 0;
	const char *matched = NULL;
	nick_verdict_t verdict;

	while (i < len) {
		unsigned int c = bytes[i];

		if (c >= 0x80u) {
			return 0;
		}
		codepoints++;
		if (codepoints > NICKFILTER_MAX_NAME_CHARS) {
			too_long = 1;
			flags |= NICK_FLAG_TOO_LONG;
			break;
		}
		if (c <= 0x1Fu || c == 0x7Fu) {
			has_control = 1;
			flags |= NICK_FLAG_CONTROL;
		}

		/* Strip a valid "^[0-9A-Za-z]" engine color escape from the
		 * comparison skeleton; count both bytes toward the length limit. */
		if (c == '^' && i + 1 < len) {
			unsigned int next = bytes[i + 1];
			if ((next >= '0' && next <= '9') ||
				(next >= 'A' && next <= 'Z') ||
				(next >= 'a' && next <= 'z')) {
				flags |= NICK_FLAG_COLOR;
				i += 2;
				codepoints++;
				if (codepoints > NICKFILTER_MAX_NAME_CHARS) {
					too_long = 1;
					flags |= NICK_FLAG_TOO_LONG;
					break;
				}
				continue;
			}
		}

		{
			unsigned int leet = nf_ascii_fold(c);
			if (leet != 0) {
				flags |= NICK_FLAG_HOMOGLYPH;
				c = leet;
			}
		}
		if (c >= 'A' && c <= 'Z') {
			c += (unsigned int)('a' - 'A');
		}

		if (c == ' ') {
			if (out_len > 0 && result->skeleton[out_len - 1] != ' ') {
				result->skeleton[out_len++] = (char)' ';
			}
		} else {
			result->skeleton[out_len++] = (char)c;
		}
		i++;
	}

	while (out_len > 0 && result->skeleton[out_len - 1] == ' ') {
		out_len--;
	}
	result->skeleton[out_len] = '\0';
	result->skeleton_bytes = (unsigned int)out_len;
	result->codepoints = codepoints;
	result->input_bytes = (unsigned int)len;
	result->flags = flags;
	result->matched_rule[0] = '\0';

	matched = nf_match_rule(result->skeleton, out_len);
	if (matched != NULL) {
		nf_copy_bounded(result->matched_rule,
			sizeof(result->matched_rule), matched);
	}

	if (has_control) {
		verdict = NICK_VERDICT_CONTROL_CHAR;
	} else if (too_long) {
		verdict = NICK_VERDICT_TOO_LONG;
	} else if (out_len == 0) {
		verdict = NICK_VERDICT_EMPTY;
	} else if (matched != NULL) {
		verdict = NICK_VERDICT_IMPERSONATION;
	} else {
		verdict = NICK_VERDICT_ACCEPT;
	}
	result->verdict = (int)verdict;
	return 1;
}

/* General strict UTF-8 / table-driven engine for inputs containing non-ASCII
 * bytes. The public NickFilter_Check() dispatcher runs the tight ASCII fast
 * path first and only calls this for Unicode / mixed input. */
static nick_verdict_t nf_check_general(const char *input, size_t len,
	nick_result_t *result)
{
	const unsigned char *p;
	size_t remain;
	size_t out_len = 0;
	unsigned int flags = 0;
	unsigned int codepoints = 0;
	int invalid_utf8 = 0;
	int has_control = 0;
	int has_invisible = 0;
	int too_long = 0;
	int matched_rule = 0;
	nick_verdict_t verdict;

	if (result == NULL) {
		return NICK_VERDICT_BAD_ARGUMENT;
	}
	/* Lean initialization: the hot path writes every field it reports and
	 * NUL-terminates the skeleton itself; clearing the whole 190-byte
	 * result on every judgment would dominate the overhead budget. */
	result->verdict = (int)NICK_VERDICT_BAD_ARGUMENT;
	result->flags = 0;
	result->codepoints = 0;
	result->input_bytes = 0;
	result->skeleton_bytes = 0;
	result->skeleton[0] = '\0';
	result->matched_rule[0] = '\0';

	if (input == NULL) {
		return NICK_VERDICT_BAD_ARGUMENT;
	}
	if (len == NICKFILTER_STRLEN) {
		len = strlen(input);
	}

	/* Hard byte window: more than 4 bytes per allowed codepoint cannot be a
	 * legal 32-codepoint nickname, so reject without scanning. */
	if (len > NICKFILTER_MAX_INPUT_BYTES) {
		result->input_bytes = NICKFILTER_MAX_INPUT_BYTES;
		result->flags = NICK_FLAG_TOO_LONG;
		result->verdict = (int)NICK_VERDICT_TOO_LONG;
		return NICK_VERDICT_TOO_LONG;
	}

	result->input_bytes = (unsigned int)len;
	p = (const unsigned char *)input;
	remain = len;

	while (remain > 0) {
		unsigned int cp;
		size_t used = 0;
		unsigned int events = 0;
		unsigned int fc;

		if (nf_decode_utf8(p, remain, &cp, &used) != 0) {
			invalid_utf8 = 1;
			flags |= NICK_FLAG_INVALID_UTF8;
			break;
		}
		p += used;
		remain -= used;
		codepoints++;

		if (codepoints > NICKFILTER_MAX_NAME_CHARS) {
			too_long = 1;
			flags |= NICK_FLAG_TOO_LONG;
			break;
		}
		if (cp > 0x7Fu) {
			flags |= NICK_FLAG_NON_ASCII;
		}

		if (cp <= 0x1Fu || cp == 0x7Fu || (cp >= 0x80u && cp <= 0x9Fu)) {
			has_control = 1;
			flags |= NICK_FLAG_CONTROL;
		}
		/* Every listed invisible codepoint is >= U+00AD, so ASCII bytes
		 * never need the binary search. */
		if (cp >= 0x80u && nf_is_invisible(cp)) {
			has_invisible = 1;
			flags |= NICK_FLAG_ZERO_WIDTH;
		}

		/* The Quake III login path keeps "^x" color escapes in netname
		 * (see Q_IsColorString / ClientCleanName in code/game/g_client.c).
		 * Strip a valid "^[0-9A-Za-z]" sequence from the comparison skeleton
		 * so a colored spoof such as "^1admin" is still judged as "admin".
		 * Both codepoints are still counted toward the length limit. */
		if (cp == '^' && remain >= 1) {
			unsigned char color_next = p[0];
			if ((color_next >= '0' && color_next <= '9') ||
				(color_next >= 'A' && color_next <= 'Z') ||
				(color_next >= 'a' && color_next <= 'z')) {
				unsigned int color_cp = 0;
				size_t color_used = 0;
				if (nf_decode_utf8(p, remain, &color_cp, &color_used) == 0 &&
					color_used == 1) {
					p += color_used;
					remain -= color_used;
					codepoints++;
					if (codepoints > NICKFILTER_MAX_NAME_CHARS) {
						too_long = 1;
						flags |= NICK_FLAG_TOO_LONG;
						break;
					}
					flags |= NICK_FLAG_COLOR;
					continue;
				}
			}
		}

		fc = nf_map_cp(cp, &events);
		fc = nf_ascii_stage(fc, 1, &events);
		if (events & NF_EV_FULLWIDTH) {
			flags |= NICK_FLAG_FULLWIDTH;
		}
		if (events & NF_EV_HOMOGLYPH) {
			flags |= NICK_FLAG_HOMOGLYPH;
		}
		if (events & NF_EV_WHITESPACE) {
			flags |= NICK_FLAG_WHITESPACE;
		}

		if (fc == ' ') {
			if (out_len > 0 && result->skeleton[out_len - 1] != ' ') {
				if (nf_encode_utf8(' ', result->skeleton,
						sizeof(result->skeleton), &out_len) != 0) {
					result->flags = flags;
					result->verdict = (int)NICK_VERDICT_BAD_ARGUMENT;
					return NICK_VERDICT_BAD_ARGUMENT;
				}
			}
		} else if (nf_encode_utf8(fc, result->skeleton,
				sizeof(result->skeleton), &out_len) != 0) {
			result->flags = flags;
			result->verdict = (int)NICK_VERDICT_BAD_ARGUMENT;
			return NICK_VERDICT_BAD_ARGUMENT;
		}
	}

	while (out_len > 0 && result->skeleton[out_len - 1] == ' ') {
		out_len--;
	}
	result->skeleton[out_len] = '\0';
	result->skeleton_bytes = (unsigned int)out_len;
	result->codepoints = codepoints;
	result->flags = flags;

	if (out_len > 0) {
		const char *rule = nf_match_rule(result->skeleton, out_len);
		if (rule != NULL) {
			matched_rule = 1;
			nf_copy_bounded(result->matched_rule,
				sizeof(result->matched_rule), rule);
		}
	}

	if (invalid_utf8) {
		verdict = NICK_VERDICT_INVALID_UTF8;
	} else if (has_control) {
		verdict = NICK_VERDICT_CONTROL_CHAR;
	} else if (has_invisible) {
		verdict = NICK_VERDICT_INVISIBLE_CHAR;
	} else if (too_long) {
		verdict = NICK_VERDICT_TOO_LONG;
	} else if (out_len == 0) {
		verdict = NICK_VERDICT_EMPTY;
	} else if (matched_rule) {
		verdict = NICK_VERDICT_IMPERSONATION;
	} else {
		verdict = NICK_VERDICT_ACCEPT;
	}

	result->verdict = (int)verdict;
	return verdict;
}

/* Public entry point: cheap argument/length gates, then the tight ASCII fast
 * path for the common login case; Unicode input goes to the general engine. */
nick_verdict_t NickFilter_Check(const char *input, size_t len,
	nick_result_t *result)
{
	if (result == NULL) {
		return NICK_VERDICT_BAD_ARGUMENT;
	}
	result->verdict = (int)NICK_VERDICT_BAD_ARGUMENT;
	result->flags = 0;
	result->codepoints = 0;
	result->input_bytes = 0;
	result->skeleton_bytes = 0;
	result->skeleton[0] = '\0';
	result->matched_rule[0] = '\0';

	if (input == NULL) {
		return NICK_VERDICT_BAD_ARGUMENT;
	}
	if (len == NICKFILTER_STRLEN) {
		len = strlen(input);
	}
	if (len > NICKFILTER_MAX_INPUT_BYTES) {
		result->input_bytes = NICKFILTER_MAX_INPUT_BYTES;
		result->flags = NICK_FLAG_TOO_LONG;
		result->verdict = (int)NICK_VERDICT_TOO_LONG;
		return NICK_VERDICT_TOO_LONG;
	}
	if (nf_check_ascii_fast(input, len, result)) {
		return (nick_verdict_t)result->verdict;
	}
	return nf_check_general(input, len, result);
}

/* Lean C-string entry used by NickFilter_CheckName() (the login-flow API).
 * It scans the NUL terminator in a single pass -- no separate strlen -- with
 * the same scan boundary as the legacy ClientCleanName loop. Pure ASCII only;
 * a high byte defers to the strict UTF-8 engine. */
static nick_verdict_t nf_check_cstring(const char *input, nick_result_t *result)
{
	const unsigned char *bytes = (const unsigned char *)input;
	size_t i = 0;
	size_t out_len = 0;
	unsigned int flags = 0;
	unsigned int codepoints = 0;
	int has_control = 0;
	int too_long = 0;
	const char *matched;
	nick_verdict_t verdict;

	while (bytes[i] != '\0') {
		unsigned int c = bytes[i];

		if (c >= 0x80u) {
			return nf_check_general(input, strlen(input), result);
		}
		codepoints++;
		if (codepoints > NICKFILTER_MAX_NAME_CHARS) {
			too_long = 1;
			flags |= NICK_FLAG_TOO_LONG;
			break;
		}
		if (c <= 0x1Fu || c == 0x7Fu) {
			has_control = 1;
			flags |= NICK_FLAG_CONTROL;
		}
		if (c == '^' && bytes[i + 1] != '\0') {
			unsigned int next = bytes[i + 1];
			if ((next >= '0' && next <= '9') ||
				(next >= 'A' && next <= 'Z') ||
				(next >= 'a' && next <= 'z')) {
				flags |= NICK_FLAG_COLOR;
				i += 2; /* skip '^' and its color character */
				codepoints++;
				if (codepoints > NICKFILTER_MAX_NAME_CHARS) {
					too_long = 1;
					flags |= NICK_FLAG_TOO_LONG;
					break;
				}
				continue;
			}
		}
		{
			unsigned int leet = nf_ascii_fold(c);
			if (leet != 0) {
				flags |= NICK_FLAG_HOMOGLYPH;
				c = leet;
			}
		}
		if (c >= 'A' && c <= 'Z') {
			c += (unsigned int)('a' - 'A');
		}
		if (c == ' ') {
			if (out_len > 0 && result->skeleton[out_len - 1] != ' ') {
				result->skeleton[out_len++] = (char)' ';
			}
		} else {
			result->skeleton[out_len++] = (char)c;
		}
		i++;
	}

	result->input_bytes = (unsigned int)i;
	while (out_len > 0 && result->skeleton[out_len - 1] == ' ') {
		out_len--;
	}
	result->skeleton[out_len] = '\0';
	result->skeleton_bytes = (unsigned int)out_len;
	result->codepoints = codepoints;
	result->flags = flags;
	result->verdict = (int)NICK_VERDICT_BAD_ARGUMENT;
	result->matched_rule[0] = '\0';

	matched = nf_match_rule(result->skeleton, out_len);
	if (matched != NULL) {
		nf_copy_bounded(result->matched_rule,
			sizeof(result->matched_rule), matched);
	}

	if (has_control) {
		verdict = NICK_VERDICT_CONTROL_CHAR;
	} else if (too_long) {
		verdict = NICK_VERDICT_TOO_LONG;
	} else if (out_len == 0) {
		verdict = NICK_VERDICT_EMPTY;
	} else if (matched != NULL) {
		verdict = NICK_VERDICT_IMPERSONATION;
	} else {
		verdict = NICK_VERDICT_ACCEPT;
	}
	result->verdict = (int)verdict;
	return verdict;
}

nick_verdict_t NickFilter_CheckName(const char *name, nick_result_t *result)
{
	if (name == NULL || result == NULL) {
		if (result != NULL) {
			result->verdict = (int)NICK_VERDICT_BAD_ARGUMENT;
		}
		return NICK_VERDICT_BAD_ARGUMENT;
	}
	return nf_check_cstring(name, result);
}

int NickFilter_AcceptsName(const char *name)
{
	nick_result_t local;

	return NickFilter_CheckName(name, &local) == NICK_VERDICT_ACCEPT;
}

size_t NickFilter_Canonicalize(const char *input, size_t len, char *out,
	size_t out_size)
{
	const unsigned char *p;
	size_t remain;
	size_t written = 0;
	size_t would_write = 0;

	if (input == NULL || out == NULL || out_size == 0) {
		return (size_t)-1;
	}
	if (len == NICKFILTER_STRLEN) {
		len = strlen(input);
	}
	p = (const unsigned char *)input;
	remain = len;
	out[0] = '\0';

	while (remain > 0) {
		unsigned int cp;
		size_t used = 0;
		unsigned int events = 0;
		unsigned int fc;
		unsigned char encoded[4];
		size_t enc_len = 0;
		size_t j;

		if (nf_decode_utf8(p, remain, &cp, &used) != 0) {
			break;
		}
		p += used;
		remain -= used;

		fc = nf_map_cp(cp, &events);
		fc = nf_ascii_stage(fc, 0, &events);

		/* Collapse whitespace runs and trim leading spaces. */
		if (fc == ' ') {
			if (would_write > 0) {
				unsigned int last;
				/* Inspect the last canonically emitted byte sequence: a
				 * trailing space is always a single ASCII byte. */
				last = (written > 0) ? (unsigned char)out[written - 1] : 0;
				if (last != ' ') {
					enc_len = 1;
					encoded[0] = (unsigned char)' ';
				}
			} else {
				continue; /* leading space */
			}
		} else if (nf_encode_utf8(fc, (char *)encoded, sizeof(encoded) + 1,
				&enc_len) != 0 || enc_len == 0) {
			break;
		}

		for (j = 0; j < enc_len; j++) {
			would_write++;
			if (written + 1 < out_size) {
				out[written++] = (char)encoded[j];
			}
		}
	}

	/* Trim a single trailing space (whitespace is always ASCII here). */
	while (written > 0 && out[written - 1] == ' ') {
		written--;
		would_write--;
	}
	out[written] = '\0';
	return would_write;
}

const char *NickFilter_VerdictString(nick_verdict_t verdict)
{
	switch (verdict) {
	case NICK_VERDICT_ACCEPT:
		return "accept";
	case NICK_VERDICT_EMPTY:
		return "empty";
	case NICK_VERDICT_TOO_LONG:
		return "too_long";
	case NICK_VERDICT_INVALID_UTF8:
		return "invalid_utf8";
	case NICK_VERDICT_CONTROL_CHAR:
		return "control_char";
	case NICK_VERDICT_INVISIBLE_CHAR:
		return "invisible_char";
	case NICK_VERDICT_IMPERSONATION:
		return "impersonation";
	case NICK_VERDICT_BAD_ARGUMENT:
		return "bad_argument";
	default:
		return "unknown";
	}
}

int NickFilter_RuleCount(void)
{
	return NICK_RULE_COUNT;
}

const char *NickFilter_RuleName(int index)
{
	if (index < 0 || index >= NICK_RULE_COUNT) {
		return NULL;
	}
	return NICK_RULES[index];
}

unsigned long NickFilter_RuleMemoryBytes(void)
{
	return (unsigned long)(sizeof(NICK_RULES) + sizeof(NICK_FOLDS) +
		sizeof(NICK_INVISIBLE));
}

int NickFilter_ValidateRules(void)
{
	int i;

	if (NICK_RULE_COUNT > NICKFILTER_MAX_RULES ||
		NICK_FOLD_COUNT > NICKFILTER_MAX_FOLD_ENTRIES ||
		NICK_INVISIBLE_COUNT > NICKFILTER_MAX_INVISIBLE) {
		return -1;
	}
	if (NickFilter_RuleMemoryBytes() > NICKFILTER_RULE_MEMORY_LIMIT) {
		return -1;
	}
	for (i = 0; i < NICK_RULE_COUNT; i++) {
		const char *rule = NICK_RULES[i];
		size_t len = strlen(rule);
		int j;

		if (len == 0 || len >= NICKFILTER_RULE_NAME_CAP) {
			return -1;
		}
		for (j = i + 1; j < NICK_RULE_COUNT; j++) {
			if (strcmp(rule, NICK_RULES[j]) == 0) {
				return -1;
			}
		}
	}
	for (i = 1; i < NICK_FOLD_COUNT; i++) {
		if (NICK_FOLDS[i - 1].from >= NICK_FOLDS[i].from) {
			return -1;
		}
	}
	for (i = 1; i < NICK_INVISIBLE_COUNT; i++) {
		if (NICK_INVISIBLE[i - 1] >= NICK_INVISIBLE[i]) {
			return -1;
		}
	}
	{
		int covered = 0;
		int g;

		for (g = 0; g < NICK_RULE_GROUP_COUNT; g++) {
			const nf_rule_group_t *group = &NICK_RULE_GROUPS[g];
			int k;

			if (group->count == 0 ||
				(int)group->start + (int)group->count > NICK_RULE_COUNT) {
				return -1;
			}
			for (k = 0; k < group->count; k++) {
				const char *rule = NICK_RULES[group->start + k];
				if ((unsigned char)rule[0] != group->first) {
					return -1;
				}
			}
			covered += (int)group->count;
		}
		if (covered != NICK_RULE_COUNT) {
			return -1;
		}
	}
	return 0;
}
