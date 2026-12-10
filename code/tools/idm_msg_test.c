/*
===========================================================================

Round-trip test for usercmd_t delta serialization with commandId.

Builds a short command stream the way CL_WritePacket() does (a nullcmd base
followed by delta-compressed commands, including a retransmit and values
near the 32-bit wrap) and decodes it the way SV_UserMove() does.  The
commandId and every other field must survive byte-for-byte, otherwise the
server could not deduplicate by commandId.

Linked against the real qcommon/msg.c with tiny stubs for the few engine
facilities it touches.

===========================================================================
*/

#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include "../qcommon/q_shared.h"
#include "../qcommon/qcommon.h"

static int failures;

#define CHECK( cond ) \
	do { \
		if ( !( cond ) ) { \
			printf( "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond ); \
			failures++; \
		} \
	} while ( 0 )

/* engine stubs ---------------------------------------------------------- */

void QDECL Com_Error( int level, const char *fmt, ... ) {
	(void) level;
	(void) fmt;
	printf( "unexpected Com_Error\n" );
	exit( 1 );
}

void QDECL Com_Printf( const char *fmt, ... ) {
	(void) fmt;
}

void QDECL Com_DPrintf( const char *fmt, ... ) {
	(void) fmt;
}

void Q_strncpyz( char *dest, const char *src, int destsize ) {
	if ( destsize == 0 ) {
		return;
	}
	while ( --destsize && *src ) {
		*dest++ = *src++;
	}
	*dest = '\0';
}

cvar_t *cl_shownet;

void Huff_addRef( huff_t *huff, byte ch ) {
	(void) huff;
	(void) ch;
}

static int huffBloc;
int Huff_getBloc( void ) {
	return huffBloc;
}
void Huff_setBloc( int bloc ) {
	huffBloc = bloc;
}

void Huff_Init( huffman_t *huff ) {
	(void) huff;
}
void Huff_putBit( int bit, byte *buf, int *offset ) {
	int byteIndex = *offset >> 3;

	if ( bit ) {
		buf[byteIndex] |= 1 << ( *offset & 7 );
	} else {
		buf[byteIndex] &= ~( 1 << ( *offset & 7 ) );
	}
	( *offset )++;
}

int Huff_getBit( byte *f, int *offset ) {
	int bit = ( f[ *offset >> 3 ] >> ( *offset & 7 ) ) & 1;

	( *offset )++;
	return bit;
}

void Huff_offsetTransmit( huff_t *huff, int ch, byte *f, int *offset, int maxbits ) {
	int i;

	(void) huff;
	(void) maxbits;
	for ( i = 0; i < 8; i++ ) {
		Huff_putBit( ( ch & ( 1 << i ) ) ? 1 : 0, f, offset );
	}
}

void Huff_offsetReceive( node_t *node, int *ch, byte *f, int *offset, int maxbits ) {
	int i;
	int value = 0;

	(void) node;
	(void) maxbits;
	for ( i = 0; i < 8; i++ ) {
		if ( Huff_getBit( f, offset ) ) {
			value |= 1 << i;
		}
	}
	*ch = value;
}

/* ----------------------------------------------------------------------- */

static usercmd_t MakeCmd( int commandId, int serverTime, int buttons ) {
	usercmd_t cmd;

	memset( &cmd, 0, sizeof( cmd ) );
	cmd.commandId = commandId;
	cmd.serverTime = serverTime;
	cmd.buttons = buttons;
	cmd.weapon = (byte)( commandId % 20 + 1 );
	/* angles are quantized to signed 16 bits on the wire */
	cmd.angles[0] = ( commandId * 997 ) & 0xFFFF;
	cmd.angles[1] = ( commandId * 1543 ) & 0xFFFF;
	cmd.angles[2] = ( commandId * 3011 ) & 0xFFFF;
	cmd.forwardmove = (signed char)( commandId % 30 );
	cmd.rightmove = (signed char)( -commandId % 30 );
	return cmd;
}

static void CheckEqual( const usercmd_t *a, const usercmd_t *b ) {
	CHECK( a->commandId == b->commandId );
	CHECK( a->serverTime == b->serverTime );
	CHECK( a->buttons == b->buttons );
	CHECK( a->weapon == b->weapon );
	CHECK( a->angles[0] == b->angles[0] );
	CHECK( a->angles[1] == b->angles[1] );
	CHECK( a->angles[2] == b->angles[2] );
	CHECK( a->forwardmove == b->forwardmove );
	CHECK( a->rightmove == b->rightmove );
	CHECK( a->upmove == b->upmove );
}

int main( void ) {
	enum { COUNT = 6 };
	usercmd_t sent[COUNT];
	usercmd_t decoded[COUNT];
	usercmd_t nullcmd;
	usercmd_t *oldcmd;
	msg_t buf;
	static byte data[MAX_MSGLEN];
	int i;
	const int key = 0x12345678;

	// stream including a retransmit (same commandId twice) and a wrap value
	sent[0] = MakeCmd( 1, 1000, BUTTON_ATTACK );
	sent[1] = MakeCmd( 2, 1010, 0 );
	sent[2] = MakeCmd( 2, 1010, 0 );				// retransmit
	sent[3] = MakeCmd( 3, 1020, BUTTON_ATTACK );
	sent[4] = MakeCmd( (int) 0xFFFFFFFEu, 1030, 0 );
	sent[5] = MakeCmd( (int) 0xFFFFFFFFu, 1040, BUTTON_ATTACK );

	MSG_Init( &buf, data, sizeof( data ) );
	MSG_Bitstream( &buf );

	memset( &nullcmd, 0, sizeof( nullcmd ) );
	oldcmd = &nullcmd;
	for ( i = 0; i < COUNT; i++ ) {
		MSG_WriteDeltaUsercmdKey( &buf, key, oldcmd, &sent[i] );
		oldcmd = &sent[i];
	}

	// decode exactly like SV_UserMove
	buf.readcount = 0;
	buf.bit = 0;
	oldcmd = &nullcmd;
	for ( i = 0; i < COUNT; i++ ) {
		MSG_ReadDeltaUsercmdKey( &buf, key, oldcmd, &decoded[i] );
		CheckEqual( &sent[i], &decoded[i] );
		oldcmd = &decoded[i];
	}

	// the duplicate really carries an identical identity
	CHECK( decoded[1].commandId == decoded[2].commandId );
	CHECK( memcmp( &decoded[1], &decoded[2], sizeof( usercmd_t ) ) == 0 );

	if ( failures ) {
		printf( "%d serialization test(s) failed\n", failures );
		return 1;
	}

	printf( "all usercmd serialization tests passed\n" );
	return 0;
}
