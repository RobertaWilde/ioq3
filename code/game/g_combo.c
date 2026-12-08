/*
===========================================================================

Melee combo timing core implementation.

===========================================================================
*/

#include "g_combo.h"

static unsigned int G_Combo_ElapsedMs( int laterMs, int earlierMs ) {
	return (unsigned int)laterMs - (unsigned int)earlierMs;
}

static int G_Combo_TimeReached( int nowMs, int targetMs ) {
	/* The signed comparison is only needed for ordinary monotonic timestamps;
	   the unsigned subtraction also keeps the helper well-defined across the
	   32-bit millisecond wrap. */
	return G_Combo_ElapsedMs( nowMs, targetMs ) < 0x80000000u;
}

static int G_Combo_TimeAfter( int nowMs, int targetMs ) {
	unsigned int elapsed = G_Combo_ElapsedMs( nowMs, targetMs );
	return elapsed != 0 && elapsed < 0x80000000u;
}

void G_Combo_Init( gComboTiming_t *timing ) {
	if ( !timing ) {
		return;
	}

	timing->attackStartMs = 0;
	timing->attackDurationMs = 0;
	timing->linkAtMs = 0;
	timing->attackEndMs = 0;
	timing->bufferExpiryMs = 0;
	timing->pressAtMs = 0;
	timing->hasPending = 0;
	timing->linkOpen = 0;
	timing->chainCount = 0;
}

void G_Combo_BeginAttack( gComboTiming_t *timing, int nowMs, int durationMs ) {
	int chained;

	if ( !timing || durationMs <= 0 ) {
		return;
	}

	chained = timing->hasPending;
	timing->chainCount += chained;

	timing->attackStartMs = nowMs;
	timing->attackDurationMs = durationMs;
	timing->linkAtMs = nowMs + durationMs * G_COMBO_LINK_PERCENT / 100;
	timing->attackEndMs = nowMs + durationMs;
	timing->bufferExpiryMs = timing->attackEndMs + G_COMBO_INPUT_BUFFER_MS;

	timing->pressAtMs = 0;
	timing->hasPending = 0;
	timing->linkOpen = 0;
}

gComboRecordResult_t G_Combo_RecordPress( gComboTiming_t *timing, int pressMs ) {
	unsigned int elapsed;
	unsigned int maximumAge;

	if ( !timing || timing->attackDurationMs <= 0 ) {
		return G_COMBO_RECORD_IGNORED;
	}

	elapsed = G_Combo_ElapsedMs( pressMs, timing->attackStartMs );
	maximumAge = (unsigned int)( timing->attackDurationMs + G_COMBO_INPUT_BUFFER_MS );
	if ( elapsed > maximumAge ) {
		return G_COMBO_RECORD_IGNORED;
	}

	timing->pressAtMs = pressMs;
	timing->hasPending = 1;
	timing->linkOpen = G_Combo_TimeReached( pressMs, timing->linkAtMs );
	return G_COMBO_RECORD_BUFFERED;
}

void G_Combo_Update( gComboTiming_t *timing, int nowMs ) {
	if ( !timing || !timing->hasPending ) {
		return;
	}

	if ( G_Combo_TimeAfter( nowMs, timing->bufferExpiryMs ) ) {
		timing->hasPending = 0;
		timing->linkOpen = 0;
		return;
	}

	if ( !timing->linkOpen && G_Combo_TimeReached( nowMs, timing->linkAtMs ) ) {
		timing->linkOpen = 1;
	}
}

int G_Combo_BufferActive( const gComboTiming_t *timing, int nowMs ) {
	if ( !timing || !timing->hasPending || !timing->linkOpen ) {
		return 0;
	}

	return !G_Combo_TimeAfter( nowMs, timing->bufferExpiryMs );
}

int G_Combo_LinkProgressPermille( const gComboTiming_t *timing, int nowMs ) {
	unsigned int elapsed;

	if ( !timing || timing->attackDurationMs <= 0 ) {
		return 0;
	}

	elapsed = G_Combo_ElapsedMs( nowMs, timing->attackStartMs );
	if ( elapsed >= (unsigned int)timing->attackDurationMs ) {
		return 1000;
	}

	return (int)( elapsed * 1000u / (unsigned int)timing->attackDurationMs );
}
