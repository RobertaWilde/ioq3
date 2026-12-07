/*
===========================================================================
Copyright (C) 1999-2005 Id Software, Inc.

This file is part of Quake III Arena source code.

Quake III Arena source code is free software; you can redistribute it
and/or modify it under the terms of the GNU General Public License as
published by the Free Software Foundation; either version 2 of the License,
or (at your option) any later version.

Quake III Arena source code is distributed in the hope that it will be
useful, but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with Quake III Arena source code; if not, write to the Free Software
Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA  02110-1301  USA
===========================================================================
*/

#define _POSIX_C_SOURCE 200809L

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "q_shared.h"
#include "qcommon.h"

#define CHECK( condition ) \
	do { \
		if ( !( condition ) ) { \
			fprintf( stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition ); \
			return 1; \
		} \
	} while ( 0 )

#define TEST_BUFFER_SIZE	4096

void MSG_Init( msg_t *msg, byte *data, int length ) {
	memset( msg, 0, sizeof( *msg ) );
	msg->data = data;
	msg->maxsize = length;
}

void MSG_WriteBits( msg_t *msg, int value, int bits ) {
	int i;

	if ( bits < 0 ) {
		bits = -bits;
	}
	if ( bits < 1 || bits > 32 || msg->bit + bits > msg->maxsize * 8 ) {
		msg->overflowed = qtrue;
		return;
	}

	for ( i = 0; i < bits; i++ ) {
		byte *target = &msg->data[( msg->bit + i ) >> 3];
		byte mask = (byte)( 1 << ( ( msg->bit + i ) & 7 ) );

		if ( ( value >> i ) & 1 ) {
			*target |= mask;
		} else {
			*target &= (byte)~mask;
		}
	}

	msg->bit += bits;
	msg->cursize = ( msg->bit >> 3 ) + 1;
}

int MSG_ReadBits( msg_t *msg, int bits ) {
	int i, value = 0;

	if ( bits < 0 ) {
		bits = -bits;
	}
	if ( bits < 1 || bits > 32 || msg->bit + bits > msg->cursize * 8 ) {
		msg->readcount = msg->cursize + 1;
		return 0;
	}

	for ( i = 0; i < bits; i++ ) {
		if ( msg->data[( msg->bit + i ) >> 3] & ( 1 << ( ( msg->bit + i ) & 7 ) ) ) {
			value |= 1 << i;
		}
	}

	msg->bit += bits;
	msg->readcount = ( msg->bit >> 3 ) + 1;
	return value;
}

static void ED_TestInitState( entityState_t *state, int number ) {
	memset( state, 0, sizeof( *state ) );
	state->number = number;
	state->eType = 0;
	state->origin[0] = 100.0f + number;
	state->origin[1] = 200.0f + number;
	state->origin[2] = 300.0f + number;
	state->angles[1] = 45.0f;
	state->modelindex = 1 + number;
}

static int ED_TestReturnsToBaseline( void ) {
	entityDeltaTable_t table;
	entityDeltaChangeset_t changeset;
	entityState_t baseline, current;

	ED_TableClear( &table );
	ED_TestInitState( &baseline, 5 );
	current = baseline;
	CHECK( ED_TableSetBaselineEntity( &table, &baseline ) );
	CHECK( ED_TableTrackEntity( &table, &current ) );
	CHECK( ED_BuildChangeset( &table, &changeset ) );
	CHECK( changeset.numRecords == 0 );

	current.origin[1] = 777.0f;
	CHECK( ED_TableTrackEntity( &table, &current ) );
	CHECK( ED_BuildChangeset( &table, &changeset ) );
	CHECK( changeset.numRecords == 1 );
	CHECK( changeset.records[0].op == ENTITY_DELTA_UPDATE );
	CHECK( changeset.records[0].numFields == 1 );

	current = baseline;
	CHECK( ED_TableTrackEntity( &table, &current ) );
	CHECK( ED_BuildChangeset( &table, &changeset ) );
	CHECK( changeset.numRecords == 0 );
	return 0;
}

static int ED_TestEntityAdd( void ) {
	entityDeltaTable_t table;
	entityDeltaChangeset_t changeset;
	entityState_t current;

	ED_TableClear( &table );
	ED_TestInitState( &current, 9 );
	CHECK( ED_TableTrackEntity( &table, &current ) );
	CHECK( ED_BuildChangeset( &table, &changeset ) );
	CHECK( ED_ValidateChangeset( &changeset ) );
	CHECK( changeset.numRecords == 1 );
	CHECK( changeset.records[0].op == ENTITY_DELTA_ADD );
	CHECK( changeset.records[0].entityNumber == 9 );
	CHECK( changeset.records[0].numFields == entityStateFieldCount );
	return 0;
}

static int ED_TestEntityRemove( void ) {
	entityDeltaTable_t table;
	entityDeltaChangeset_t changeset;
	entityState_t baseline;

	ED_TableClear( &table );
	ED_TestInitState( &baseline, 8 );
	CHECK( ED_TableSetBaselineEntity( &table, &baseline ) );
	ED_TableFinishFrame( &table );
	CHECK( ED_BuildChangeset( &table, &changeset ) );
	CHECK( changeset.numRecords == 1 );
	CHECK( changeset.records[0].op == ENTITY_DELTA_REMOVE );
	CHECK( changeset.records[0].entityNumber == 8 );
	return 0;
}

static int ED_TestLostBaselineResendsAll( void ) {
	entityDeltaTable_t table;
	entityDeltaChangeset_t changeset;
	entityState_t states[3];

	ED_TableClear( &table );
	ED_TestInitState( &states[0], 1 );
	ED_TestInitState( &states[1], 2 );
	ED_TestInitState( &states[2], 3 );
	CHECK( ED_TableSetBaselineEntity( &table, &states[0] ) );
	CHECK( ED_TableSetBaselineEntity( &table, &states[1] ) );
	CHECK( ED_TableTrackEntity( &table, &states[0] ) );
	CHECK( ED_TableTrackEntity( &table, &states[1] ) );
	CHECK( ED_BuildChangeset( &table, &changeset ) );
	CHECK( changeset.numRecords == 0 );

	ED_TableLoseBaseline( &table );
	CHECK( ED_TableTrackEntity( &table, &states[0] ) );
	CHECK( ED_TableTrackEntity( &table, &states[1] ) );
	CHECK( ED_TableTrackEntity( &table, &states[2] ) );
	CHECK( ED_BuildChangeset( &table, &changeset ) );
	CHECK( changeset.numRecords == 3 );
	CHECK( changeset.records[0].op == ENTITY_DELTA_ADD );
	CHECK( changeset.records[1].op == ENTITY_DELTA_ADD );
	CHECK( changeset.records[2].op == ENTITY_DELTA_ADD );
	return 0;
}

static int ED_TestWireRoundTrip( void ) {
	entityDeltaTable_t table;
	entityDeltaChangeset_t changeset, received;
	entityState_t baseline, changed, added;
	byte encoded[TEST_BUFFER_SIZE];
	msg_t writeMsg, readMsg;
	int i, payloadBits;

	ED_TableClear( &table );
	ED_TestInitState( &baseline, 10 );
	changed = baseline;
	changed.origin[0] = 1234.5f;
	changed.angles[0] = 90.0f;
	ED_TestInitState( &added, 11 );

	CHECK( ED_TableSetBaselineEntity( &table, &baseline ) );
	CHECK( ED_TableTrackEntity( &table, &changed ) );
	CHECK( ED_TableTrackEntity( &table, &added ) );
	CHECK( ED_BuildChangeset( &table, &changeset ) );
	CHECK( ED_ValidateChangeset( &changeset ) );
	CHECK( changeset.numRecords == 2 );

	memset( encoded, 0, sizeof( encoded ) );
	MSG_Init( &writeMsg, encoded, sizeof( encoded ) );
	ED_WriteChangeset( &writeMsg, &changeset );
	CHECK( !writeMsg.overflowed );

	MSG_Init( &readMsg, encoded, writeMsg.cursize );
	readMsg.cursize = writeMsg.cursize;
	CHECK( ED_ReadChangeset( &readMsg, &received ) );
	CHECK( received.numRecords == changeset.numRecords );

	for ( i = 0; i < changeset.numRecords; i++ ) {
		int field;

		CHECK( received.records[i].entityNumber == changeset.records[i].entityNumber );
		CHECK( received.records[i].op == changeset.records[i].op );
		CHECK( received.records[i].numFields == changeset.records[i].numFields );
		for ( field = 0; field < changeset.records[i].numFields; field++ ) {
			CHECK( received.records[i].fieldIndex[field] == changeset.records[i].fieldIndex[field] );
			CHECK( received.records[i].fieldValue[field] == changeset.records[i].fieldValue[field] );
		}
	}

	payloadBits = writeMsg.bit;
	if ( payloadBits > 64 ) {
		encoded[payloadBits / 16] ^= 0x40;
	}

	MSG_Init( &readMsg, encoded, writeMsg.cursize );
	readMsg.cursize = writeMsg.cursize;
	CHECK( !ED_ReadChangeset( &readMsg, &received ) );
	return 0;
}

static int ED_TestPerformance1000( void ) {
	static entityDeltaTable_t table;
	static entityDeltaChangeset_t changeset;
	static entityState_t baseline[1000], current[1000];
	const int iterations = 100;
	struct timespec start, end;
	double elapsedMs, perGenerationMs;
	int i, iteration;

	ED_TableClear( &table );
	for ( i = 0; i < 1000; i++ ) {
		ED_TestInitState( &baseline[i], i );
		current[i] = baseline[i];
		CHECK( ED_TableSetBaselineEntity( &table, &baseline[i] ) );
	}
	for ( i = 0; i < 1000; i++ ) {
		current[i].origin[0] += 1.0f;
		current[i].angles[1] += 2.0f;
		current[i].frame = i;
	}

	clock_gettime( CLOCK_MONOTONIC, &start );
	for ( iteration = 0; iteration < iterations; iteration++ ) {
		ED_TableClear( &table );
		for ( i = 0; i < 1000; i++ ) {
			CHECK( ED_TableSetBaselineEntity( &table, &baseline[i] ) );
		}
		for ( i = 0; i < 1000; i++ ) {
			CHECK( ED_TableTrackEntity( &table, &current[i] ) );
		}
		ED_TableFinishFrame( &table );
		CHECK( ED_BuildChangeset( &table, &changeset ) );
	}
	clock_gettime( CLOCK_MONOTONIC, &end );

	elapsedMs = ( end.tv_sec - start.tv_sec ) * 1000.0 +
		( end.tv_nsec - start.tv_nsec ) / 1000000.0;
	perGenerationMs = elapsedMs / iterations;
	printf( "1000 entities changeset generation: %.4f ms (limit 1.0000 ms)\n",
		perGenerationMs );
	CHECK( perGenerationMs < 1.0 );
	CHECK( changeset.numRecords == 1000 );
	return 0;
}

int main( void ) {
	CHECK( ED_TestReturnsToBaseline() == 0 );
	CHECK( ED_TestEntityAdd() == 0 );
	CHECK( ED_TestEntityRemove() == 0 );
	CHECK( ED_TestLostBaselineResendsAll() == 0 );
	CHECK( ED_TestWireRoundTrip() == 0 );
	CHECK( ED_TestPerformance1000() == 0 );
	printf( "entity delta tests passed\n" );
	return 0;
}
