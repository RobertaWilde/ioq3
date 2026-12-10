/*
===========================================================================

Standalone unit tests for the idempotent usercmd window (q_idempotent.c).

These run outside the engine and prove the three delivery guarantees:

  1. a command applied once is never applied again, whether the duplicate is
     an immediate resubmit, a retransmit, or a replay after reconnect;
  2. replaying the same commandId returns the recorded result unchanged;
  3. a late duplicate cannot reorder or undo commands that already took
     effect - it is classified as a duplicate and left untouched.

Build (also wired up as the q3-idempotency-test CMake target):
  cc -I code code/tools/idm_test.c code/qcommon/q_idempotent.c -o /tmp/idm_test

===========================================================================
*/

#include <stdio.h>
#include <string.h>

#include "../qcommon/q_idempotent.h"

static int failures;

#define CHECK( cond ) \
	do { \
		if ( !( cond ) ) { \
			printf( "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond ); \
			failures++; \
		} \
	} while ( 0 )

static idmResult_t MakeResult( int commandTime ) {
	idmResult_t result;

	memset( &result, 0, sizeof( result ) );
	result.commandTime = commandTime;
	result.applied = 1;
	return result;
}

static void Record( idempotentWindow_t *window, unsigned int commandId, int commandTime ) {
	idmResult_t result = MakeResult( commandTime );

	IDM_Record( window, commandId, &result );
}

/*
================
TestBasicDedup

Same command submitted repeatedly (network jitter duplicate + retransmit +
post-reconnect replay) is FIRST once and DUPLICATE every time after.
================
*/
static void TestBasicDedup( void ) {
	idempotentWindow_t window;
	idmResult_t result;

	IDM_Clear( &window );

	CHECK( IDM_Classify( &window, 42 ) == IDM_FIRST );
	Record( &window, 42, 1000 );

	// immediate duplicate submission
	CHECK( IDM_Classify( &window, 42 ) == IDM_DUPLICATE );
	// simulated retransmit of an older packet
	CHECK( IDM_Classify( &window, 42 ) == IDM_DUPLICATE );
	// simulated replay after the client reconnects (same stable id)
	CHECK( IDM_Classify( &window, 42 ) == IDM_DUPLICATE );

	CHECK( IDM_LookupResult( &window, 42, &result ) == qtrue );
	CHECK( result.commandTime == 1000 );
	CHECK( result.applied == 1 );
}

/*
================
TestDeterministicReplay

The same input replayed twice yields exactly the same stored result.
================
*/
static void TestDeterministicReplay( void ) {
	idempotentWindow_t window;
	idmResult_t first;
	idmResult_t second;

	IDM_Clear( &window );

	CHECK( IDM_Classify( &window, 7 ) == IDM_FIRST );
	Record( &window, 7, 2500 );

	CHECK( IDM_Classify( &window, 7 ) == IDM_DUPLICATE );
	CHECK( IDM_LookupResult( &window, 7, &first ) == qtrue );

	CHECK( IDM_Classify( &window, 7 ) == IDM_DUPLICATE );
	CHECK( IDM_LookupResult( &window, 7, &second ) == qtrue );

	CHECK( first.commandTime == second.commandTime );
	CHECK( first.applied == second.applied );
	CHECK( memcmp( &first, &second, sizeof( first ) ) == 0 );
}

/*
================
TestOrderingPreserved

Newer commands apply in order; a duplicate of an older command arriving
after newer commands took effect is rejected and changes nothing.
================
*/
static void TestOrderingPreserved( void ) {
	idempotentWindow_t window;

	IDM_Clear( &window );

	CHECK( IDM_Classify( &window, 10 ) == IDM_FIRST );
	Record( &window, 10, 10 );
	CHECK( IDM_Classify( &window, 11 ) == IDM_FIRST );
	Record( &window, 11, 11 );
	CHECK( IDM_Classify( &window, 12 ) == IDM_FIRST );
	Record( &window, 12, 12 );

	// late duplicate of the fire command, delivered out of order
	CHECK( IDM_Classify( &window, 10 ) == IDM_DUPLICATE );
	// commands 11 and 12 remain untouched and still recognized as applied
	CHECK( IDM_Classify( &window, 11 ) == IDM_DUPLICATE );
	CHECK( IDM_Classify( &window, 12 ) == IDM_DUPLICATE );
	// the stream can still advance normally
	CHECK( IDM_Classify( &window, 13 ) == IDM_FIRST );
}

/*
================
TestWindowAging

Commands older than the bitmap window are STALE (discarded, never executed
again), while commands inside the window and new commands stay correct.
================
*/
static void TestWindowAging( void ) {
	idempotentWindow_t window;
	unsigned int id;

	IDM_Clear( &window );

	Record( &window, 1, 1 );

	// advance the high-water mark past the window
	for ( id = 2; id <= IDM_WINDOW_BITS + 5; id++ ) {
		CHECK( IDM_Classify( &window, id ) == IDM_FIRST );
		Record( &window, id, (int) id );
	}

	// the very first command has aged out and must not re-execute
	CHECK( IDM_Classify( &window, 1 ) == IDM_STALE );
	// a recent command is still remembered
	CHECK( IDM_Classify( &window, IDM_WINDOW_BITS ) == IDM_DUPLICATE );
	// the newest one
	CHECK( IDM_Classify( &window, IDM_WINDOW_BITS + 5 ) == IDM_DUPLICATE );
	// and progress continues
	CHECK( IDM_Classify( &window, IDM_WINDOW_BITS + 6 ) == IDM_FIRST );
}

/*
================
TestCounterWrap

The modular comparison must stay correct when the 32-bit counter wraps.
================
*/
static void TestCounterWrap( void ) {
	idempotentWindow_t window;
	unsigned int base = 0xFFFFFFF8u;
	unsigned int i;

	IDM_Clear( &window );

	for ( i = 0; i < 16; i++ ) {
		unsigned int id = base + i;

		CHECK( IDM_Classify( &window, id ) == IDM_FIRST );
		Record( &window, id, (int) id );
		CHECK( IDM_Classify( &window, id ) == IDM_DUPLICATE );
	}

	// id wrapped to small values; they must still be seen as duplicates
	CHECK( IDM_Classify( &window, 0u ) == IDM_DUPLICATE );
	CHECK( IDM_Classify( &window, 1u ) == IDM_DUPLICATE );
	// next logical command after the wrap is new
	CHECK( IDM_Classify( &window, 8u ) == IDM_FIRST );
}

/*
================
TestClear
================
*/
static void TestClear( void ) {
	idempotentWindow_t window;

	IDM_Clear( &window );
	Record( &window, 99, 99 );
	CHECK( IDM_Classify( &window, 99 ) == IDM_DUPLICATE );

	IDM_Clear( &window );
	CHECK( IDM_Classify( &window, 99 ) == IDM_FIRST );
}

/*
================
TestReRecordIsStable

Recording the same commandId twice must not move the high-water mark or
corrupt a neighbouring command's slot.
================
*/
static void TestReRecordIsStable( void ) {
	idempotentWindow_t window;

	IDM_Clear( &window );

	Record( &window, 20, 20 );
	Record( &window, 21, 21 );
	Record( &window, 20, 20 );	// duplicate re-record

	CHECK( IDM_Classify( &window, 20 ) == IDM_DUPLICATE );
	CHECK( IDM_Classify( &window, 21 ) == IDM_DUPLICATE );
	CHECK( window.highId == 21 );
}

/*
================
TestLargeGapResync

After a gap wider than the window (long disconnect), old commands are stale
and the new stream is accepted from its own commandId onward.
================
*/
static void TestLargeGapResync( void ) {
	idempotentWindow_t window;

	IDM_Clear( &window );

	Record( &window, 5, 5 );
	Record( &window, 5 + IDM_WINDOW_BITS + 50, 999 );

	CHECK( IDM_Classify( &window, 5 ) == IDM_STALE );
	CHECK( IDM_Classify( &window, 5 + IDM_WINDOW_BITS + 50 ) == IDM_DUPLICATE );
	CHECK( IDM_Classify( &window, 5 + IDM_WINDOW_BITS + 51 ) == IDM_FIRST );
}

int main( void ) {
	TestBasicDedup();
	TestDeterministicReplay();
	TestOrderingPreserved();
	TestWindowAging();
	TestCounterWrap();
	TestClear();
	TestReRecordIsStable();
	TestLargeGapResync();

	if ( failures ) {
		printf( "%d test(s) failed\n", failures );
		return 1;
	}

	printf( "all idempotency tests passed\n" );
	return 0;
}
