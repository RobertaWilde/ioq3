#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#include "cl_spectator_delay.h"

#define TEST_ASSERT( condition ) do { \
	if ( !( condition ) ) { \
		fprintf( stderr, "%s:%d: assertion failed: %s\n", __FILE__, __LINE__, #condition ); \
		exit( 1 ); \
	} \
} while ( 0 )

static void TestTargetZero( void ) {
	spectatorDelaySession_t session;
	int sourceTime;
	int i;

	SpectatorDelay_Init( &session, 0, 1000 );
	TEST_ASSERT( session.targetDelayMs == 0 );
	TEST_ASSERT( session.playbackSpeed == 1.0f );

	sourceTime = 1000;
	for ( i = 0; i < 20; i++ ) {
		sourceTime += 16;
		SpectatorDelay_Advance( &session, sourceTime, 16 );
		TEST_ASSERT( session.currentBufferMs == 0 );
		TEST_ASSERT( session.targetDelayMs == 0 );
		TEST_ASSERT( session.playbackState != SPECTATOR_PLAYBACK_FAST );
	}
}

static void TestPrimingAndInsufficientBuffer( void ) {
	spectatorDelaySession_t session;
	int sourceTime;
	int i;

	SpectatorDelay_Init( &session, 1000, 0 );
	sourceTime = 0;
	for ( i = 0; i < 20; i++ ) {
		sourceTime += 50;
		SpectatorDelay_Advance( &session, sourceTime, 50 );
		TEST_ASSERT( session.playheadTimeMs == 0 );
	}
	TEST_ASSERT( session.currentBufferMs >= 1000 );

	// A target change while running uses slow playback instead of a freeze.
	SpectatorDelay_SetTarget( &session, 2000 );
	SpectatorDelay_Advance( &session, sourceTime + 50, 50 );
	sourceTime += 50;
	TEST_ASSERT( session.playbackState == SPECTATOR_PLAYBACK_SLOW );
	TEST_ASSERT( session.playbackSpeed < 1.0f );
	TEST_ASSERT( session.currentBufferMs < session.targetDelayMs );
}

static void TestStarvedBuffer( void ) {
	spectatorDelaySession_t session;

	SpectatorDelay_Init( &session, 0, 0 );
	SpectatorDelay_SetTarget( &session, 2000 );
	SpectatorDelay_Advance( &session, 50, 50 );

	TEST_ASSERT( session.currentBufferMs == 50 );
	TEST_ASSERT( session.playbackState == SPECTATOR_PLAYBACK_STARVED );
	TEST_ASSERT( session.playbackSpeed == 0.0f );
}

static void TestFastForwardCatchUp( void ) {
	spectatorDelaySession_t session;
	int sourceTime;
	int i;
	int initialPlayhead;

	SpectatorDelay_Init( &session, 500, 0 );
	sourceTime = 0;
	for ( i = 0; i < 12; i++ ) {
		sourceTime += 50;
		SpectatorDelay_Advance( &session, sourceTime, 50 );
	}

	// A burst of snapshots creates extra buffered history.
	sourceTime += 1000;
	initialPlayhead = session.playheadTimeMs;
	SpectatorDelay_Advance( &session, sourceTime, 50 );

	TEST_ASSERT( session.playbackState == SPECTATOR_PLAYBACK_FAST );
	TEST_ASSERT( session.playbackSpeed > 1.0f );
	TEST_ASSERT( session.playbackSpeed <= SPECTATOR_DELAY_MAX_SPEED );
	TEST_ASSERT( session.playheadTimeMs > initialPlayhead );
	TEST_ASSERT( session.stats.fastForwardFrames > 0 );

	for ( i = 0; i < 50; i++ ) {
		sourceTime += 50;
		SpectatorDelay_Advance( &session, sourceTime, 50 );
	}
	TEST_ASSERT( session.playbackState == SPECTATOR_PLAYBACK_RUNNING );
	TEST_ASSERT( session.currentBufferMs <= session.targetDelayMs + SPECTATOR_DELAY_DEADBAND_MS );
}

static void TestPlayerPause( void ) {
	spectatorDelaySession_t session;
	int sourceTime;
	int i;
	int pausedPlayhead;

	SpectatorDelay_Init( &session, 1000, 0 );
	sourceTime = 0;
	for ( i = 0; i < 20; i++ ) {
		sourceTime += 50;
		SpectatorDelay_Advance( &session, sourceTime, 50 );
	}

	for ( i = 0; i < 20; i++ ) {
		SpectatorDelay_Advance( &session, sourceTime, 16 );
	}

	TEST_ASSERT( session.sourcePaused );
	TEST_ASSERT( session.playbackState == SPECTATOR_PLAYBACK_PAUSED );
	TEST_ASSERT( session.playbackSpeed == 0.0f );
	TEST_ASSERT( session.stats.pausedFrames > 0 );

	pausedPlayhead = session.playheadTimeMs;
	SpectatorDelay_Advance( &session, sourceTime, 16 );
	TEST_ASSERT( session.playheadTimeMs == pausedPlayhead );
}

static void Test64SpectatorScheduling( void ) {
	spectatorDelaySession_t sessions[64];
	int sourceTimes[64];
	int i;
	int frame;
	int rounds;
	clock_t start;
	clock_t end;
	double averageMs;

	for ( i = 0; i < 64; i++ ) {
		SpectatorDelay_Init( &sessions[i], 2000, 0 );
		sourceTimes[i] = 0;
	}

	// Reach the target delay, then measure steady-state scheduling.
	for ( frame = 0; frame < 100; frame++ ) {
		for ( i = 0; i < 64; i++ ) {
			sourceTimes[i] += 50;
		}
		SpectatorDelay_AdvanceAll( sessions, 64, sourceTimes, 50 );
	}

	rounds = 100000;
	start = clock();
	for ( frame = 0; frame < rounds; frame++ ) {
		for ( i = 0; i < 64; i++ ) {
			sourceTimes[i] += 50;
		}
		SpectatorDelay_AdvanceAll( sessions, 64, sourceTimes, 50 );
	}
	end = clock();

	averageMs = 1000.0 * (double)( end - start ) / CLOCKS_PER_SEC / rounds;
	printf( "64 spectator sessions: %.4f ms/frame\n", averageMs );
	TEST_ASSERT( averageMs <= 0.5 );
}

int main( void ) {
	TestTargetZero();
	TestPrimingAndInsufficientBuffer();
	TestStarvedBuffer();
	TestFastForwardCatchUp();
	TestPlayerPause();
	Test64SpectatorScheduling();
	puts( "spectator delay tests passed" );
	return 0;
}
