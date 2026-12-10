/*
 * Verbatim algorithm of ClientCleanName() from code/game/g_client.c
 * (ioquake3 baseline a9db5c95), with minimal local shims for the engine
 * helpers Q_COLOR_ESCAPE / Q_IsColorString / ColorIndex / Q_strncpyz.
 */

#include "client_clean_name_baseline.h"

#include <ctype.h>
#include <string.h>

#define BASELINE_Q_COLOR_ESCAPE	'^'

#define BaselineColorIndex(c)	(((c) - '0') & 0x07)

static int BaselineQIsColorString(const char *p)
{
	if (!p) {
		return 0;
	}
	if (p[0] != BASELINE_Q_COLOR_ESCAPE) {
		return 0;
	}
	if (p[1] == 0) {
		return 0;
	}
	if (p[1] < 0) {
		return 0;
	}
	return isalnum((unsigned char)p[1]) != 0;
}

static void BaselineQStrncpyz(char *dest, const char *src, int destSize)
{
	if (destSize < 1) {
		return;
	}
	if (!src) {
		src = "";
	}
	strncpy(dest, src, (size_t)destSize - 1);
	dest[destSize - 1] = '\0';
}

/*
============
ClientCleanName (baseline copy)
============
*/
void BaselineClientCleanName(const char *in, char *out, int outSize)
{
	int outpos = 0, colorlessLen = 0, spaces = 0;

	/* discard leading spaces */
	for (; *in == ' '; in++) {
	}

	for (; *in && outpos < outSize - 1; in++) {
		out[outpos] = *in;

		if (*in == ' ') {
			/* don't allow too many consecutive spaces */
			if (spaces > 2) {
				continue;
			}

			spaces++;
		} else if (outpos > 0 && out[outpos - 1] == BASELINE_Q_COLOR_ESCAPE) {
			if (BaselineQIsColorString(&out[outpos - 1])) {
				colorlessLen--;

				if (BaselineColorIndex(*in) == 0) {
					/* Disallow color black in names to prevent players
					 * from getting advantage playing in front of black
					 * backgrounds */
					outpos--;
					continue;
				}
			} else {
				spaces = 0;
				colorlessLen++;
			}
		} else {
			spaces = 0;
			colorlessLen++;
		}

		outpos++;
	}

	out[outpos] = '\0';

	/* don't allow empty names */
	if (*out == '\0' || colorlessLen == 0) {
		BaselineQStrncpyz(out, "UnnamedPlayer", outSize);
	}
}
