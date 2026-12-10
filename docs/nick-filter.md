# Nickname Filter Component

`code/qcommon/nick_filter.h` / `code/qcommon/nick_filter.c` is a self-contained,
dependency-free nickname gate for the ioquake3 login / userinfo path. It is a
pure, stateless, fixed-table C component (C99; also compiles under the q3lcc
QVM toolchain) that the game module calls directly from
`ClientSanitizeName()` in `code/game/g_client.c`.

It addresses the operational problem where players spoof official / leaderboard
identities with full-width characters, Cyrillic/Greek look-alikes, leet
substitutions, CJK near-shape variants and invisible zero-width characters,
forcing staff to clean the rankings by hand every day.

## API

```c
nick_verdict_t NickFilter_Check(const char *input, size_t len,
                               nick_result_t *result);
nick_verdict_t NickFilter_CheckName(const char *name, nick_result_t *result);
int            NickFilter_AcceptsName(const char *name);
size_t         NickFilter_Canonicalize(const char *input, size_t len,
                                       char *out, size_t outSize);
const char    *NickFilter_VerdictString(nick_verdict_t verdict);
int            NickFilter_RuleCount(void);
const char    *NickFilter_RuleName(int index);
unsigned long  NickFilter_RuleMemoryBytes(void);
int            NickFilter_ValidateRules(void);
```

`NickFilter_Check()` is the core entry. `len` is the byte length, or
`NICKFILTER_STRLEN` for a NUL-terminated string (the login flow uses
`NickFilter_CheckName()`). The caller owns `nick_result_t`; the function never
allocates, never calls `abort`/`exit`, and writes only inside `result` and
caller-provided buffers.

Verdicts are observable codes:

| Verdict | Meaning |
| --- | --- |
| `NICK_VERDICT_ACCEPT` | Passes every check |
| `NICK_VERDICT_EMPTY` | Empty / only whitespace |
| `NICK_VERDICT_TOO_LONG` | More than `NICKFILTER_MAX_NAME_CHARS` (32, matching `MAX_NAME_LENGTH`) codepoints, or more than `NICKFILTER_MAX_INPUT_BYTES` (128) bytes |
| `NICK_VERDICT_INVALID_UTF8` | Malformed / overlong / surrogate / out-of-range UTF-8 |
| `NICK_VERDICT_CONTROL_CHAR` | C0/C1 control or DEL |
| `NICK_VERDICT_INVISIBLE_CHAR` | Zero-width / format / bidi / tag / Hangul-filler characters |
| `NICK_VERDICT_IMPERSONATION` | Canonical skeleton matches a protected rule (`result.matched_rule`) |
| `NICK_VERDICT_BAD_ARGUMENT` | NULL pointers / invalid arguments |

`nick_result_t.flags` is a bitmask (`NICK_FLAG_FULLWIDTH`,
`NICK_FLAG_HOMOGLYPH`, `NICK_FLAG_ZERO_WIDTH`, `NICK_FLAG_CONTROL`,
`NICK_FLAG_NON_ASCII`, `NICK_FLAG_WHITESPACE`, `NICK_FLAG_TOO_LONG`,
`NICK_FLAG_INVALID_UTF8`, `NICK_FLAG_COLOR`) describing what the scanner
found, and `result.skeleton` is the canonical folded / lower-cased /
whitespace-trimmed comparison form.

## Policy pipeline (single streaming pass)

1. **Strict UTF-8 decode** with explicit rejection of overlong encodings
   (`C0/C1`, `E0 80..9F`, `F0 80..9F`), surrogates (`ED A0..BF`), sequences
   above `U+10FFFF` (`F4 90..`) and truncated sequences.
2. **Length gate**: 32 codepoints maximum (the engine `MAX_NAME_LENGTH`);
   inputs longer than 128 bytes are rejected without scanning. Both limits are
   compile-time constants.
3. **Control characters**: `U+0000..U+001F`, `U+007F`, `U+0080..U+009F`.
4. **Zero-width / invisible / format characters**: a sorted binary-searched
   set (ZWSP/ZWNJ/ZWJ/LRM/RLM, soft hyphen, bidi embeds/overrides/isolates,
   word joiner and invisible operators, BOM, Hangul fillers, interlinear
   anchors) plus the `U+E0000..U+E007F` tag range.
5. **Full-width / half-width folding**: `U+FF01..U+FF5E` maps arithmetically
   to ASCII `!..~`; `U+FF5F/FF60` map to parentheses; `U+3000` and common
   Unicode spaces (`U+00A0`, `U+2000..U+200A`, `U+202F`, `U+205F`) fold to
   ASCII space with run collapse / trim.
6. **Homoglyph / near-shape folding**: a sorted static table maps
   high-frequency Cyrillic, Greek and Latin-extended look-alikes to canonical
   ASCII (e.g. `А U+0410 -> a`, `д U+0434 -> d`, `і U+0456 -> i`), leet
   substitutions (`0->o`, `1->i`, `3->e`, `4->a`, `@->a`, ...), and CJK
   near-shape / traditional-to-simplified variants used by the protected
   Chinese rules (`菅 U+83C5 -> 管`, `埋 U+57CB -> 理`, `宫 U+5BAB -> 官`,
   `板 U+677F -> 版`, `栽 U+683D -> 裁`, `王 U+738B -> 主`,
   `統 U+7D71 -> 统`, `運 U+904B -> 运`, ...).
7. **Engine color escapes**: a valid `^[0-9A-Za-z]` Quake color sequence is
   stripped from the comparison skeleton so `^1admin` is judged as `admin`;
   both characters still count toward the length limit.
8. **Protected-rule matching**: the canonical skeleton is matched exactly
   against 30 fixed rules (official / administrator / staff handles and their
   Chinese equivalents: `admin`, `administrator`, `root`, `gm`,
   `gamemaster`, `game master`, `operator`, `ops`, `moderator`, `mod`,
   `staff`, `official(s)`, `support`, `helpdesk`, `管理员`, `管理員`,
   `系统管理员`, `系統管理員`, `超级管理员`, `超管`, `官方`, `官方客服`,
   `客服`, `运营`, `運營`, `裁判`, `版主`, `斑竹`). Rules are grouped by
   first UTF-8 byte with an O(1) group selector, so a no-match costs one
   switch plus at most a handful of candidate comparisons.

Policy precedence is deterministic: invalid UTF-8 > control > invisible >
too-long > empty > impersonation > accept. Feature flags are accumulated for
observability regardless of the final verdict.

## Memory bound

All rule data is `static const` with fixed capacities:

| Table | Capacity |
| --- | --- |
| Protected rules (`NICK_RULES`) | `NICKFILTER_MAX_RULES` = 40 rows × `NICKFILTER_RULE_NAME_CAP` = 40 bytes |
| Fold map (`NICK_FOLDS`) | ≤ `NICKFILTER_MAX_FOLD_ENTRIES` = 256 entries × 8 bytes |
| Invisible set (`NICK_INVISIBLE`) | ≤ `NICKFILTER_MAX_INVISIBLE` = 48 × 4 bytes |

The compile-time check `nf_memory_cap_check` fails the build if the reserved
tables exceed `NICKFILTER_RULE_MEMORY_LIMIT` (8192 bytes); the current
footprint reported by `NickFilter_RuleMemoryBytes()` is about 2.8 KB.
`NickFilter_ValidateRules()` verifies capacities, the ceiling, sorted/unique
tables and the first-byte rule groups; the test suite asserts it on every run.
Per-call stack usage is one `nick_result_t` (~190 bytes) plus small locals;
there is no heap allocation.

## Threading

The component has no mutable global state: every table is read-only and every
judgment keeps its state on the caller's stack / in the caller-provided
result. Concurrent calls are therefore safe with no locks and produce
identical results for identical input. The concurrency test spawns 1000
threads behind a barrier, each running 32 rounds over a 49-case corpus and
comparing every verdict / flags / skeleton / matched rule against a
single-thread reference; it is clean under ThreadSanitizer.

## Login-flow integration

`ClientUserinfoChanged()` in `code/game/g_client.c` (the single chokepoint
used by `ClientConnect` and every userinfo update) now calls
`ClientSanitizeName()`:

- `NickFilter_CheckName()` judges the raw `name` value from the userinfo.
- On rejection the server logs `NickFilter: rejected client N ...`
  (verdict, flags, matched rule), sends the client a
  `print "Nickname rejected by the name filter (...)"` command, and forces
  `client->pers.netname` to the engine placeholder `UnnamedPlayer`. The
  spoofed name therefore never reaches the scoreboard / rankings
  (`g_rankings.c` consumes `pers.netname`).
- On acceptance the legacy `ClientCleanName()` runs unchanged to preserve
  Quake color-code handling, space collapsing and the `MAX_NETNAME` buffer
  truncation.

The component source is listed in `cmake/basegame.cmake` `GAME_SOURCES`, so it
is linked into both the native `qagame` shared module and the q3lcc `qagame.qvm`
(the header is Q3_VM-aware and the implementation avoids libc functions not
present in the VM subset).

## Verification

```sh
# One-click: strict unit suite + ASan/UBSan + TSan + benchmark + CTest
bash tests/run_nick_filter_checks.sh

# Standalone functional / adversarial / fuzz / 1000-thread suite
cc -std=c11 -Wall -Wextra -Werror -pthread \
  tests/nick_filter_test.c code/qcommon/nick_filter.c \
  tests/client_clean_name_baseline.c -o nick_filter_test
./nick_filter_test

# Overhead benchmark vs the verbatim baseline ClientCleanName
cc -std=c11 -O2 -pthread tests/nick_filter_bench.c \
  code/qcommon/nick_filter.c tests/client_clean_name_baseline.c -o nick_filter_bench
./nick_filter_bench --check

# CMake / CTest
cmake -S . -B build -G Ninja -DBUILD_TESTS=ON -DBUILD_CLIENT=OFF \
  -DBUILD_GAME_QVMS=OFF
cmake --build build --target nick_filter_test
ctest --test-dir build --output-on-failure
```

The suite contains 252,437 checks across the four required input classes,
every C0/C1/DEL control byte, a 15-case malformed-UTF-8 corpus, 50,000
deterministic random adversarial byte strings (run under ASan/UBSan), buffer
bounds / NULL arguments / `Canonicalize` truncation checks, the login-pipeline
simulation against the verbatim legacy cleaner, and the 1000-thread
determinism test. Evidence logs and the Chinese acceptance record live in
`artifacts/verification/`.

## Performance notes

The benchmark compares `NickFilter_CheckName()` against the verbatim baseline
`ClientCleanName()` copied from the pre-change `g_client.c`. On this machine
(GCC 15, `-O2`, 16 cores) the component's median aggregate cost is ~22 ns per
judgment (hard `--check` budget 200 ns); common ASCII cases cost ~5–15 ns and
Unicode/adversarial cases ~13–56 ns. The raw micro-ratio against the trivial
leaf byte-copy is ~1.3–2.0× for realistic-length ASCII names and higher for
the table-driven Unicode classes, because the legacy cleaner performs none of
the mandated validation / folding / matching. Both arms are tens of
nanoseconds; the login path is dominated by userinfo parsing and network I/O,
so the added cost is negligible. The hot path is a single pass with direct
indexed / binary-searched const tables and no allocation or synchronization.
