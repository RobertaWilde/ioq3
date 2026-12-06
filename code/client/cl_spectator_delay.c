#include "cl_spectator_delay.h"

static int SpectatorDelay_ClampTarget( int targetDelayMs ) {
	if ( targetDelayMs < 0 ) {
		return 0;
	}
	if ( targetDelayMs > SPECTATOR_DELAY_MAX_MS ) {
		return SPECTATOR_DELAY_MAX_MS;
	}
	return targetDelayMs;
}

static int SpectatorDelay_UpdateBuffer( spectatorDelaySession_t *session ) {
	int buffer;

	buffer = session->sourceTimeMs - session->playheadTimeMs;
	if ( buffer < 0 ) {
		buffer = 0;
	}
	session->currentBufferMs = buffer;
	return buffer;
}

static void SpectatorDelay_SampleStats( spectatorDelaySession_t *session, int buffer ) {
	int deviation;

	deviation = buffer - session->targetDelayMs;
	session->stats.deviationMs = deviation;

	if ( session->stats.deviationSamples == 0 ) {
		session->stats.minDeviationMs = deviation;
		session->stats.maxDeviationMs = deviation;
	} else {
		if ( deviation < session->stats.minDeviationMs ) {
			session->stats.minDeviationMs = deviation;
		}
		if ( deviation > session->stats.maxDeviationMs ) {
			session->stats.maxDeviationMs = deviation;
		}
	}

	session->stats.absDeviationSumMs += abs( deviation );
	session->stats.deviationSamples++;

	if ( !session->priming && !session->sourcePaused ) {
		if ( deviation < -SPECTATOR_DELAY_DEADBAND_MS ) {
			session->stats.underrunFrames++;
		} else if ( deviation > SPECTATOR_DELAY_DEADBAND_MS ) {
			session->stats.overrunFrames++;
		}
	}
}

void SpectatorDelay_Reset( spectatorDelaySession_t *session ) {
	if ( !session ) {
		return;
	}
	Com_Memset( session, 0, sizeof( *session ) );
}

void SpectatorDelay_Init( spectatorDelaySession_t *session, int targetDelayMs, int sourceTimeMs ) {
	int target;

	if ( !session ) {
		return;
	}

	Com_Memset( session, 0, sizeof( *session ) );
	target = SpectatorDelay_ClampTarget( targetDelayMs );

	session->active = qtrue;
	session->targetDelayMs = target;
	session->playheadMs = sourceTimeMs;
	session->playheadTimeMs = sourceTimeMs;
	session->sourceTimeMs = sourceTimeMs;
	session->lastSourceTimeMs = sourceTimeMs;
	session->currentBufferMs = 0;
	session->priming = target > 0 ? qtrue : qfalse;
	session->playbackState = session->priming ? SPECTATOR_PLAYBACK_PRIMING : SPECTATOR_PLAYBACK_RUNNING;
	session->playbackSpeed = session->priming ? 0.0f : 1.0f;
}

void SpectatorDelay_SetTarget( spectatorDelaySession_t *session, int targetDelayMs ) {
	int target;

	if ( !session ) {
		return;
	}

	target = SpectatorDelay_ClampTarget( targetDelayMs );
	if ( target == session->targetDelayMs ) {
		return;
	}

	session->targetDelayMs = target;

	if ( !session->active ) {
		return;
	}

	if ( target == 0 ) {
		// Zero delay means "live": jump the playhead to the source instead
		// of slowly draining a buffer that the user explicitly disabled.
		session->playheadMs = session->sourceTimeMs;
		session->playheadTimeMs = session->sourceTimeMs;
		session->priming = qfalse;
		session->playbackState = SPECTATOR_PLAYBACK_RUNNING;
		session->playbackSpeed = 1.0f;
		session->currentBufferMs = 0;
	} else {
		// A changed target is reached by the normal slow/fast playback
		// control.  Only a fresh session uses the priming freeze.
		session->priming = qfalse;
	}
}

int SpectatorDelay_Advance( spectatorDelaySession_t *session, int sourceTimeMs, int frameTimeMs ) {
	int buffer;
	int deviation;
	int oldPlayheadMs;
	double requestedSpeed;
	double swept;
	double actualSpeed;
	qboolean sourceAdvanced;

	if ( !session || !session->active ) {
		return 0;
	}

	if ( frameTimeMs < 0 ) {
		frameTimeMs = 0;
	}

	sourceAdvanced = sourceTimeMs > session->lastSourceTimeMs ? qtrue : qfalse;
	if ( sourceAdvanced ) {
		session->sourceStallMs = 0;
		session->sourcePaused = qfalse;
	} else {
		session->sourceStallMs += frameTimeMs;
		if ( session->sourceStallMs >= SPECTATOR_DELAY_PAUSE_MS ) {
			session->sourcePaused = qtrue;
		}
	}
	session->lastSourceTimeMs = sourceTimeMs;
	session->sourceTimeMs = sourceTimeMs;

	buffer = SpectatorDelay_UpdateBuffer( session );
	oldPlayheadMs = session->playheadTimeMs;
	requestedSpeed = 1.0;

	if ( session->sourcePaused ) {
		requestedSpeed = 0.0;
		session->playbackState = SPECTATOR_PLAYBACK_PAUSED;
		session->stats.pausedFrames++;
	} else if ( session->priming ) {
		requestedSpeed = 0.0;
		session->playbackState = SPECTATOR_PLAYBACK_PRIMING;
		if ( buffer >= session->targetDelayMs ) {
			session->priming = qfalse;
			session->playbackState = SPECTATOR_PLAYBACK_RUNNING;
		}
	} else {
		// Compare the buffer after this frame's nominal 1x advance.  At
		// 20 Hz snapshots arrive in 50 ms steps, so comparing the raw
		// pre-frame buffer would keep fast mode oscillating at the edge.
		deviation = buffer - session->targetDelayMs - frameTimeMs;
		if ( deviation > SPECTATOR_DELAY_DEADBAND_MS ) {
			requestedSpeed = 1.0 + (double)( deviation - SPECTATOR_DELAY_DEADBAND_MS ) / SPECTATOR_DELAY_SLEW_MS;
			if ( requestedSpeed > SPECTATOR_DELAY_MAX_SPEED ) {
				requestedSpeed = SPECTATOR_DELAY_MAX_SPEED;
			}
			session->playbackState = SPECTATOR_PLAYBACK_FAST;
			session->stats.fastForwardFrames++;
		} else if ( deviation < -SPECTATOR_DELAY_DEADBAND_MS ) {
			if ( buffer < SPECTATOR_DELAY_SAFETY_MS ) {
				requestedSpeed = 0.0;
				session->playbackState = SPECTATOR_PLAYBACK_STARVED;
			} else {
				requestedSpeed = 1.0 + (double)( deviation + SPECTATOR_DELAY_DEADBAND_MS ) / SPECTATOR_DELAY_SLEW_MS;
				if ( requestedSpeed < SPECTATOR_DELAY_MIN_SPEED ) {
					requestedSpeed = SPECTATOR_DELAY_MIN_SPEED;
				}
				session->playbackState = SPECTATOR_PLAYBACK_SLOW;
			}
			session->stats.slowMotionFrames++;
		} else {
			session->playbackState = SPECTATOR_PLAYBACK_RUNNING;
		}
	}

	swept = (double)frameTimeMs * requestedSpeed;
	session->playheadMs += swept;
	if ( session->playheadMs > session->sourceTimeMs ) {
		session->playheadMs = session->sourceTimeMs;
	}
	// Playback must never move backwards, even if the target was reduced.
	if ( session->playheadMs < oldPlayheadMs ) {
		session->playheadMs = oldPlayheadMs;
	}
	session->playheadTimeMs = (int)session->playheadMs;

	if ( frameTimeMs > 0 ) {
		actualSpeed = (double)( session->playheadTimeMs - oldPlayheadMs ) / frameTimeMs;
	} else {
		actualSpeed = 0.0;
	}
	if ( actualSpeed < 0.0 ) {
		actualSpeed = 0.0;
	}
	session->playbackSpeed = (float)actualSpeed;

	buffer = SpectatorDelay_UpdateBuffer( session );
	SpectatorDelay_SampleStats( session, buffer );

	return session->playheadTimeMs;
}

void SpectatorDelay_AdvanceAll( spectatorDelaySession_t *sessions, int count,
	const int *sourceTimes, int frameTimeMs ) {
	int i;

	if ( !sessions || !sourceTimes || count <= 0 ) {
		return;
	}

	for ( i = 0; i < count; i++ ) {
		SpectatorDelay_Advance( &sessions[i], sourceTimes[i], frameTimeMs );
	}
}

const char *SpectatorDelay_StateName( spectatorPlaybackState_t state ) {
	switch ( state ) {
		case SPECTATOR_PLAYBACK_PRIMING:
			return "priming";
		case SPECTATOR_PLAYBACK_RUNNING:
			return "running";
		case SPECTATOR_PLAYBACK_SLOW:
			return "slow";
		case SPECTATOR_PLAYBACK_FAST:
			return "fast";
		case SPECTATOR_PLAYBACK_STARVED:
			return "starved";
		case SPECTATOR_PLAYBACK_PAUSED:
			return "paused";
		default:
			return "unknown";
	}
}
