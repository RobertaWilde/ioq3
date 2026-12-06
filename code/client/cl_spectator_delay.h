#ifndef CL_SPECTATOR_DELAY_H
#define CL_SPECTATOR_DELAY_H

#include "../qcommon/q_shared.h"

#define SPECTATOR_DELAY_MAX_MS			5000
#define SPECTATOR_DELAY_DEADBAND_MS		100
#define SPECTATOR_DELAY_PAUSE_MS		150
#define SPECTATOR_DELAY_SAFETY_MS		100
#define SPECTATOR_DELAY_SLEW_MS			250
#define SPECTATOR_DELAY_MIN_SPEED		0.25f
#define SPECTATOR_DELAY_MAX_SPEED		2.0f

typedef enum {
	SPECTATOR_PLAYBACK_PRIMING,
	SPECTATOR_PLAYBACK_RUNNING,
	SPECTATOR_PLAYBACK_SLOW,
	SPECTATOR_PLAYBACK_FAST,
	SPECTATOR_PLAYBACK_STARVED,
	SPECTATOR_PLAYBACK_PAUSED
} spectatorPlaybackState_t;

typedef struct spectatorDelayStats_s {
	int		deviationMs;			// current buffer minus target delay
	int		minDeviationMs;
	int		maxDeviationMs;
	double	absDeviationSumMs;
	int		deviationSamples;
	int		underrunFrames;
	int		overrunFrames;
	int		fastForwardFrames;
	int		slowMotionFrames;
	int		pausedFrames;
} spectatorDelayStats_t;

typedef struct spectatorDelaySession_s {
	qboolean	active;			// spectator session state
	int			targetDelayMs;		// requested delay
	int			currentBufferMs;	// buffered delay
	float		playbackSpeed;		// applied playback rate

	double		playheadMs;
	int			playheadTimeMs;
	int			sourceTimeMs;
	int			lastSourceTimeMs;
	int			sourceStallMs;
	qboolean	sourcePaused;
	qboolean	priming;
	spectatorPlaybackState_t playbackState;

	spectatorDelayStats_t stats;
} spectatorDelaySession_t;

void SpectatorDelay_Reset( spectatorDelaySession_t *session );
void SpectatorDelay_Init( spectatorDelaySession_t *session, int targetDelayMs, int sourceTimeMs );
void SpectatorDelay_SetTarget( spectatorDelaySession_t *session, int targetDelayMs );
int SpectatorDelay_Advance( spectatorDelaySession_t *session, int sourceTimeMs, int frameTimeMs );
void SpectatorDelay_AdvanceAll( spectatorDelaySession_t *sessions, int count,
	const int *sourceTimes, int frameTimeMs );
const char *SpectatorDelay_StateName( spectatorPlaybackState_t state );

#endif
