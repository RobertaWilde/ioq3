/*
===========================================================================

Melee combo timing core.

The core uses absolute millisecond timestamps.  Callers must not accumulate
frame durations, because repeated integer truncation would make the combo
window drift during a long session.

The 70% link point is derived from the gauntlet attack duration used by
PM_Weapon() (400 ms).  A press at or after the link point is buffered and is
replayed as an attack intention until the next swing starts.  Presses sampled
slightly before the link point are retained and opened at the same absolute
link time, so the result does not depend on the render frame rate.

===========================================================================
*/

#ifndef G_COMBO_H
#define G_COMBO_H

#define G_COMBO_LINK_PERCENT			70
#define G_COMBO_ATTACK_DURATION_MS		400
#define G_COMBO_INPUT_BUFFER_MS		250

typedef enum {
	G_COMBO_RECORD_IGNORED = 0,
	G_COMBO_RECORD_BUFFERED = 1
} gComboRecordResult_t;

typedef struct {
	int		attackStartMs;
	int		attackDurationMs;
	int		linkAtMs;
	int		attackEndMs;
	int		bufferExpiryMs;

	int		pressAtMs;
	int		hasPending;
	int		linkOpen;
	int		chainCount;
} gComboTiming_t;

void G_Combo_Init( gComboTiming_t *timing );

/* Start a new melee swing timeline.  A pending buffered press becomes the
   next chain and increments chainCount. */
void G_Combo_BeginAttack( gComboTiming_t *timing, int nowMs, int durationMs );

/* Record one physical attack-edge timestamp from a command. */
gComboRecordResult_t G_Combo_RecordPress( gComboTiming_t *timing, int pressMs );

/* Advance the absolute-time window state.  This is safe to call once per
   processed command/frame. */
void G_Combo_Update( gComboTiming_t *timing, int nowMs );

/* Returns true while a buffered press has reached the 70% link point and is
   still inside its input buffer. */
int G_Combo_BufferActive( const gComboTiming_t *timing, int nowMs );

/* Continuous attack progress in permille (0..1000), independent of frame
   count. */
int G_Combo_LinkProgressPermille( const gComboTiming_t *timing, int nowMs );

#endif
