#ifndef CLIENT_CLEAN_NAME_BASELINE_H
#define CLIENT_CLEAN_NAME_BASELINE_H

/*
 * Faithful standalone copy of the pre-change nickname cleaner shipped in
 * ioquake3's code/game/g_client.c (ClientCleanName) at baseline commit
 * a9db5c955668e2696a31e040c0967ff9e09ac70e.
 *
 * It exists so the test suite and the overhead benchmark can compare the new
 * NickFilter against the exact "existing implementation" without pulling in
 * the whole game module. The function body is kept verbatim in
 * client_clean_name_baseline.c; only the engine helper names are replaced by
 * local semantics-preserving shims.
 */

void BaselineClientCleanName(const char *in, char *out, int outSize);

#endif
