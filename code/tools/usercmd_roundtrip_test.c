/*
===========================================================================

Round-trip tests for commandId in MSG_WriteDeltaUsercmdKey().

These exercise the compact "+1" form used inside a packet, the 16-bit
form used for a short reconnect gap, and the 32-bit absolute form used
after a long disconnect.

===========================================================================
*/

#include "../qcommon/q_shared.h"
#include "../qcommon/qcommon.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;

#define CHECK( condition ) do { \
	if ( !( condition ) ) { \
		printf( "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition ); \
		failures++; \
	} \
} while ( 0 )

cvar_t *cl_shownet;

void MSG_WriteDeltaKey( msg_t *msg, int key, int oldV, int newV, int bits );

void QDECL Com_Error( int code, const char *fmt, ... ) {
	(void)code;
	(void)fmt;
	abort();
}

void QDECL Com_Printf( const char *fmt, ... ) {
	(void)fmt;
}

void Q_strncpyz( char *dest, const char *src, int destsize ) {
	if ( destsize <= 0 ) {
		return;
	}
	strncpy( dest, src, (size_t)destsize - 1 );
	dest[destsize - 1] = '\0';
}

static void TestRoundTrip( int fromId, int toId ) {
	byte data[256];
	msg_t writeMsg;
	msg_t readMsg;
	usercmd_t from;
	usercmd_t to;
	usercmd_t decoded;

	memset( &from, 0, sizeof( from ) );
	memset( &to, 0, sizeof( to ) );
	from.serverTime = 1000;
	from.commandId = fromId;
	from.angles[0] = 100;
	from.angles[1] = 200;
	from.angles[2] = 300;
	from.buttons = 1;
	from.weapon = 7;
	from.forwardmove = 5;
	from.rightmove = -3;
	from.upmove = 2;

	to.serverTime = 1016;
	to.commandId = toId;
	to.angles[0] = 110;
	to.angles[1] = 220;
	to.angles[2] = 330;
	to.buttons = 1;
	to.weapon = 7;
	to.forwardmove = 6;
	to.rightmove = -2;
	to.upmove = 1;

	MSG_Init( &writeMsg, data, sizeof( data ) );
	MSG_Bitstream( &writeMsg );
	MSG_WriteDeltaUsercmdKey( &writeMsg, 0x12345678, &from, &to );

	MSG_Init( &readMsg, data, writeMsg.cursize );
	readMsg.cursize = writeMsg.cursize;
	MSG_BeginReading( &readMsg );
	memset( &decoded, 0, sizeof( decoded ) );
	MSG_ReadDeltaUsercmdKey( &readMsg, 0x12345678, &from, &decoded );

	CHECK( decoded.serverTime == to.serverTime );
	CHECK( decoded.commandId == to.commandId );
	CHECK( decoded.angles[0] == to.angles[0] );
	CHECK( decoded.angles[1] == to.angles[1] );
	CHECK( decoded.angles[2] == to.angles[2] );
	CHECK( decoded.buttons == to.buttons );
	CHECK( decoded.weapon == to.weapon );
	CHECK( decoded.forwardmove == to.forwardmove );
	CHECK( decoded.rightmove == to.rightmove );
	CHECK( decoded.upmove == to.upmove );
}

static void WriteBaselineUsercmd( msg_t *msg, int key, usercmd_t *from, usercmd_t *to ) {
	if ( to->serverTime - from->serverTime < 256 ) {
		MSG_WriteBits( msg, 1, 1 );
		MSG_WriteBits( msg, to->serverTime - from->serverTime, 8 );
	} else {
		MSG_WriteBits( msg, 0, 1 );
		MSG_WriteBits( msg, to->serverTime, 32 );
	}
	if ( from->angles[0] == to->angles[0] &&
		from->angles[1] == to->angles[1] &&
		from->angles[2] == to->angles[2] &&
		from->forwardmove == to->forwardmove &&
		from->rightmove == to->rightmove &&
		from->upmove == to->upmove &&
		from->buttons == to->buttons &&
		from->weapon == to->weapon ) {
		MSG_WriteBits( msg, 0, 1 );
		return;
	}
	key ^= to->serverTime;
	MSG_WriteBits( msg, 1, 1 );
	MSG_WriteDeltaKey( msg, key, from->angles[0], to->angles[0], 16 );
	MSG_WriteDeltaKey( msg, key, from->angles[1], to->angles[1], 16 );
	MSG_WriteDeltaKey( msg, key, from->angles[2], to->angles[2], 16 );
	MSG_WriteDeltaKey( msg, key, from->forwardmove, to->forwardmove, 8 );
	MSG_WriteDeltaKey( msg, key, from->rightmove, to->rightmove, 8 );
	MSG_WriteDeltaKey( msg, key, from->upmove, to->upmove, 8 );
	MSG_WriteDeltaKey( msg, key, from->buttons, to->buttons, 16 );
	MSG_WriteDeltaKey( msg, key, from->weapon, to->weapon, 8 );
}

static void TestPacketOverhead( void ) {
	byte baselineData[512];
	byte newData[512];
	msg_t baselineMsg;
	msg_t newMsg;
	usercmd_t nullcmd;
	usercmd_t cmds[4];
	usercmd_t oldcmd;
	int i;

	memset( &nullcmd, 0, sizeof( nullcmd ) );
	for ( i = 0; i < 4; i++ ) {
		memset( &cmds[i], 0, sizeof( cmds[i] ) );
		cmds[i].serverTime = 1000 + i * 16;
		cmds[i].commandId = 50000 + i;
		cmds[i].angles[0] = 100 + i;
		cmds[i].angles[1] = 200 + i * 2;
		cmds[i].angles[2] = 300 - i;
		cmds[i].buttons = ( i & 1 ) ? 1 : 0;
		cmds[i].weapon = 7;
		cmds[i].forwardmove = 60 + i;
		cmds[i].rightmove = -10 + i;
		cmds[i].upmove = i;
	}

	MSG_Init( &baselineMsg, baselineData, sizeof( baselineData ) );
	MSG_Bitstream( &baselineMsg );
	oldcmd = nullcmd;
	for ( i = 0; i < 4; i++ ) {
		WriteBaselineUsercmd( &baselineMsg, 0x12345678, &oldcmd, &cmds[i] );
		oldcmd = cmds[i];
	}

	MSG_Init( &newMsg, newData, sizeof( newData ) );
	MSG_Bitstream( &newMsg );
	oldcmd = nullcmd;
	for ( i = 0; i < 4; i++ ) {
		MSG_WriteDeltaUsercmdKey( &newMsg, 0x12345678, &oldcmd, &cmds[i] );
		oldcmd = cmds[i];
	}

	// Charge the same 20-byte packet header to both forms.
	CHECK( ( newMsg.cursize + 20 ) * 10 <= ( baselineMsg.cursize + 20 ) * 12 );
	printf( "usercmd packet overhead: baseline=%d new=%d\n",
		baselineMsg.cursize + 20, newMsg.cursize + 20 );
}

int main( void ) {
	TestRoundTrip( 1, 2 );
	TestRoundTrip( 100, 101 );
	TestRoundTrip( 100, 400 );
	TestRoundTrip( 100000, 200000 );
	TestRoundTrip( 0, 1 );
	TestPacketOverhead();

	if ( failures ) {
		printf( "%d test(s) failed\n", failures );
		return 1;
	}
	printf( "usercmd commandId round-trip tests passed\n" );
	return 0;
}
