/*
===========================================================================

Standalone checks for the frame-rate independent melee combo core.

Build and run:
    cc -std=c99 -O2 -Wall -Wextra -Wshadow -Wstrict-prototypes \
       -Wformat=2 -Icode/game \
       tests/combo_timing_test.c code/game/g_combo.c -o /tmp/combo_timing_test
    /tmp/combo_timing_test

The Monte Carlo section replays the same deterministic press-time sequence at
30, 60 and 144 frames/s.  The one-hour section uses absolute millisecond
timestamps for 3600 attacks and checks that the 70% window does not move.

===========================================================================
*/

#define _POSIX_C_SOURCE 199309L

#include <stdio.h>
#include <time.h>

#include "g_combo.h"

static int checks = 0;
static int failures = 0;

#define CHECK( condition ) do { \
	checks++; \
	if ( !( condition ) ) { \
		failures++; \
		printf( "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition ); \
	} \
} while ( 0 )

#define CHECK_INT( actual, expected ) do { \
	int actual_value_ = ( actual ); \
	int expected_value_ = ( expected ); \
	checks++; \
	if ( actual_value_ != expected_value_ ) { \
		failures++; \
		printf( "FAIL %s:%d: %s = %d, expected %d\n", \
			__FILE__, __LINE__, #actual, actual_value_, expected_value_ ); \
	} \
} while ( 0 )

static int FrameTimeMs( int frame, int fps ) {
	return (int)( (long long)frame * 1000 / fps );
}

static double NowMs( void ) {
	struct timespec ts;

	clock_gettime( CLOCK_MONOTONIC, &ts );
	return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1000000.0;
}

static unsigned int testRngState;

static int RandomJitterMs( void ) {
	testRngState = testRngState * 1664525u + 1013904223u;
	return (int)( ( testRngState >> 16 ) % 21u ) - 10;
}

static void TestExactPhaseAtEveryFrameRate( void ) {
	const int fpsList[3] = { 30, 60, 144 };
	int rateIndex;

	for ( rateIndex = 0; rateIndex < 3; rateIndex++ ) {
		const int fps = fpsList[rateIndex];
		gComboTiming_t timing;
		int frame;
		int recorded = 0;
		int chained = 0;

		G_Combo_Init( &timing );
		G_Combo_BeginAttack( &timing, 0, G_COMBO_ATTACK_DURATION_MS );
		CHECK_INT( G_Combo_LinkProgressPermille( &timing, 280 ), 700 );

		for ( frame = 0; frame < 120; frame++ ) {
			int now = FrameTimeMs( frame, fps );

			/* Use the frame-quantized command timestamp, not the ideal
			   continuous 280 ms instant. */
			if ( !recorded && now >= 280 ) {
				CHECK_INT( G_Combo_RecordPress( &timing, now ),
					G_COMBO_RECORD_BUFFERED );
				recorded = 1;
			}

			G_Combo_Update( &timing, now );

			if ( now >= G_COMBO_ATTACK_DURATION_MS
				&& G_Combo_BufferActive( &timing, now ) ) {
				G_Combo_BeginAttack( &timing, now,
					G_COMBO_ATTACK_DURATION_MS );
				chained++;
				break;
			}
		}

		CHECK( recorded );
		CHECK_INT( chained, 1 );
		CHECK_INT( timing.chainCount, 1 );
		printf( "exact 70%% phase at %3d fps: chained\n", fps );
	}
}

static void TestWindowBoundaries( void ) {
	gComboTiming_t timing;

	G_Combo_Init( &timing );
	G_Combo_BeginAttack( &timing, 0, G_COMBO_ATTACK_DURATION_MS );
	CHECK_INT( G_Combo_RecordPress( &timing, 280 ),
		G_COMBO_RECORD_BUFFERED );
	G_Combo_Update( &timing, 280 );
	CHECK( G_Combo_BufferActive( &timing, 280 ) );
	G_Combo_BeginAttack( &timing, 400, G_COMBO_ATTACK_DURATION_MS );
	CHECK_INT( timing.chainCount, 1 );

	G_Combo_Init( &timing );
	G_Combo_BeginAttack( &timing, 0, G_COMBO_ATTACK_DURATION_MS );
	CHECK_INT( G_Combo_RecordPress( &timing, 270 ),
		G_COMBO_RECORD_BUFFERED );
	G_Combo_Update( &timing, 279 );
	CHECK( !G_Combo_BufferActive( &timing, 279 ) );
	G_Combo_Update( &timing, 280 );
	CHECK( G_Combo_BufferActive( &timing, 280 ) );

	G_Combo_Init( &timing );
	G_Combo_BeginAttack( &timing, 0, G_COMBO_ATTACK_DURATION_MS );
	G_Combo_RecordPress( &timing, 280 );
	G_Combo_Update( &timing, 650 );
	CHECK( G_Combo_BufferActive( &timing, 650 ) );
	G_Combo_Update( &timing, 651 );
	CHECK( !G_Combo_BufferActive( &timing, 651 ) );

	G_Combo_Init( &timing );
	G_Combo_BeginAttack( &timing, 0, G_COMBO_ATTACK_DURATION_MS );
	CHECK_INT( G_Combo_RecordPress( &timing, 651 ),
		G_COMBO_RECORD_IGNORED );
}

#define COMBO_PROBABILITY_TRIALS	20000

static void TestFrameRateProbabilityConsistency( void ) {
	const int fpsList[3] = { 30, 60, 144 };
	int successCounts[3] = { 0, 0, 0 };
	int rateIndex;

	for ( rateIndex = 0; rateIndex < 3; rateIndex++ ) {
		const int fps = fpsList[rateIndex];
		int trial;

		/* Reset the same deterministic sequence for every frame rate. */
		testRngState = 0x73019u;

		for ( trial = 0; trial < COMBO_PROBABILITY_TRIALS; trial++ ) {
			int physicalPressMs = 280 + RandomJitterMs();
			gComboTiming_t timing;
			int frame;
			int recorded = 0;
			int connected = 0;

			G_Combo_Init( &timing );
			G_Combo_BeginAttack( &timing, 0,
				G_COMBO_ATTACK_DURATION_MS );

			for ( frame = 0; frame < 120; frame++ ) {
				int now = FrameTimeMs( frame, fps );

				if ( !recorded && now >= physicalPressMs ) {
					G_Combo_RecordPress( &timing, now );
					recorded = 1;
				}

				G_Combo_Update( &timing, now );

				if ( now >= G_COMBO_ATTACK_DURATION_MS
					&& G_Combo_BufferActive( &timing, now ) ) {
					G_Combo_BeginAttack( &timing, now,
						G_COMBO_ATTACK_DURATION_MS );
					connected = 1;
					break;
				}
			}

			CHECK( recorded );
			successCounts[rateIndex] += connected;
		}

		printf( "probability at %3d fps: %d/%d = %.4f\n",
			fps, successCounts[rateIndex], COMBO_PROBABILITY_TRIALS,
			100.0 * successCounts[rateIndex] / COMBO_PROBABILITY_TRIALS );
	}

	{
		int minimum = successCounts[0];
		int maximum = successCounts[0];
		int difference;
		int allowedDifference = COMBO_PROBABILITY_TRIALS * 2 / 100;
		int i;

		for ( i = 1; i < 3; i++ ) {
			if ( successCounts[i] < minimum ) {
				minimum = successCounts[i];
			}
			if ( successCounts[i] > maximum ) {
				maximum = successCounts[i];
			}
		}
		difference = maximum - minimum;
		printf( "frame-rate success count spread: %d trials "
			"(allowed %d, 2%% threshold)\n", difference,
			allowedDifference );
		CHECK( difference <= allowedDifference );
	}
}

static void TestOneHourAbsoluteTimeline( void ) {
	const int fpsList[3] = { 30, 60, 144 };
	int rateIndex;

	for ( rateIndex = 0; rateIndex < 3; rateIndex++ ) {
		const int fps = fpsList[rateIndex];
		gComboTiming_t timing;
		int cycle;

		G_Combo_Init( &timing );

		for ( cycle = 0; cycle < 3600; cycle++ ) {
			int startMs = cycle * 1000;
			int frame;
			int chained = 0;

			G_Combo_BeginAttack( &timing, startMs,
				G_COMBO_ATTACK_DURATION_MS );
			CHECK_INT( timing.linkAtMs - startMs, 280 );
			CHECK_INT( timing.attackEndMs - startMs, 400 );
			CHECK_INT( timing.bufferExpiryMs - startMs, 650 );

			CHECK_INT( G_Combo_RecordPress( &timing, startMs + 280 ),
				G_COMBO_RECORD_BUFFERED );

			for ( frame = 0; frame < 80; frame++ ) {
				int now = startMs + FrameTimeMs( frame, fps );

				G_Combo_Update( &timing, now );
				if ( now >= startMs + G_COMBO_ATTACK_DURATION_MS
					&& G_Combo_BufferActive( &timing, now ) ) {
					G_Combo_BeginAttack( &timing, now,
						G_COMBO_ATTACK_DURATION_MS );
					chained = 1;
					break;
				}
			}

			CHECK( chained );
		}

		CHECK_INT( timing.chainCount, 3600 );
		printf( "one-hour absolute timeline at %3d fps: 3600 chains, "
			"window offset fixed at 280 ms\n", fps );
	}
}

typedef struct {
	int active;
	int wasPressed;
	int down[2];
	unsigned downtime;
	unsigned msec;
} benchmarkButton_t;

static float BenchmarkKeyState( benchmarkButton_t *key, int frameMsec,
	int frameTime ) {
	int msec = (int)key->msec;
	float value;

	key->msec = 0;
	if ( key->active ) {
		if ( !key->downtime ) {
			msec = frameTime;
		} else {
			msec += frameTime - (int)key->downtime;
		}
		key->downtime = (unsigned)frameTime;
	}

	value = (float)msec / (float)frameMsec;
	if ( value < 0.0f ) {
		value = 0.0f;
	} else if ( value > 1.0f ) {
		value = 1.0f;
	}
	return value;
}

/* Mirrors the per-frame button scan and movement-key fraction work in
   CL_CmdButtons()/CL_KeyMove()/CL_AdjustAngles(). */
static unsigned int ProcessLegacyInputFrame( benchmarkButton_t *buttons,
	benchmarkButton_t *moveKeys, int frameMsec, int frameTime,
	volatile float *moveSink ) {
	unsigned int result = 0;
	float movement = 0.0f;
	int i;

	for ( i = 0; i < 15; i++ ) {
		if ( buttons[i].active || buttons[i].wasPressed ) {
			result |= 1u << i;
		}
		buttons[i].wasPressed = 0;
	}

	for ( i = 0; i < 8; i++ ) {
		movement += BenchmarkKeyState( &moveKeys[i], frameMsec, frameTime );
	}

	*moveSink = movement;
	return result;
}

static double BestInputCostNs( int useCombo ) {
	enum { ITERATIONS = 200000 };
	enum { REPEATS = 9 };
	benchmarkButton_t buttons[15];
	benchmarkButton_t moveKeys[8];
	gComboTiming_t timing;
	volatile unsigned int sinkBits = 0;
	volatile float moveSink = 0.0f;
	double best = 1.0e9;
	int repeat;
	int i;

	for ( i = 0; i < 15; i++ ) {
		buttons[i].active = ( i == 0 );
		buttons[i].wasPressed = ( i == 1 || i == 7 );
		buttons[i].down[0] = i + 1;
		buttons[i].down[1] = 0;
		buttons[i].downtime = 0;
		buttons[i].msec = 0;
	}
	for ( i = 0; i < 8; i++ ) {
		moveKeys[i].active = ( i < 4 );
		moveKeys[i].wasPressed = 0;
		moveKeys[i].down[0] = i + 10;
		moveKeys[i].down[1] = 0;
		moveKeys[i].downtime = (unsigned)( i * 17 );
		moveKeys[i].msec = 0;
	}

	G_Combo_Init( &timing );
	G_Combo_BeginAttack( &timing, 0, G_COMBO_ATTACK_DURATION_MS );
	G_Combo_RecordPress( &timing, 280 );

	for ( repeat = 0; repeat < REPEATS; repeat++ ) {
		double start = NowMs();
		for ( i = 0; i < ITERATIONS; i++ ) {
			int frameTime = i % 100000;
			unsigned int bits = ProcessLegacyInputFrame( buttons, moveKeys,
				16, frameTime, &moveSink );

			if ( useCombo && timing.hasPending ) {
				G_Combo_Update( &timing, frameTime );
				if ( G_Combo_BufferActive( &timing, frameTime ) ) {
					bits |= 1u;
				}
			}

			sinkBits ^= bits;
		}
		{
			double elapsedNs = ( NowMs() - start ) * 1.0e6 / ITERATIONS;
			if ( elapsedNs < best ) {
				best = elapsedNs;
			}
		}
	}

	CHECK( sinkBits != 0xFFFFFFFFu );
	return best;
}

static void TestInputProcessingCost( void ) {
	double baselineNs = BestInputCostNs( 0 );
	double withComboNs = BestInputCostNs( 1 );
	double overheadNs = withComboNs - baselineNs;
	double ratio = withComboNs / baselineNs;

	printf( "input cost best-of-9: baseline=%.3f ns/frame, "
		"with combo=%.3f ns/frame, overhead=%.3f ns, ratio=%.4f\n",
		baselineNs, withComboNs, overheadNs, ratio );

	/* The added work is a constant-time branch/state update with no
	   allocation, syscall or frame-count accumulation.  Allow one nanosecond
	   of timer noise in addition to the required 5% regression budget. */
	CHECK( overheadNs >= -1.0 );
	CHECK( withComboNs <= baselineNs * 1.05 + 1.0 );
}

int main( void ) {
	TestExactPhaseAtEveryFrameRate();
	TestWindowBoundaries();
	TestFrameRateProbabilityConsistency();
	TestOneHourAbsoluteTimeline();
	TestInputProcessingCost();

	printf( "combo timing checks: %d checks, %d failures\n",
		checks, failures );

	if ( failures != 0 ) {
		puts( "combo timing tests failed" );
		return 1;
	}

	puts( "all combo timing tests passed" );
	return 0;
}
