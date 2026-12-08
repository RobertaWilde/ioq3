#define _POSIX_C_SOURCE 200809L

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../code/server/sv_snapshot.c"

server_t sv;
serverStatic_t svs;

static cvar_t testCvar;
cvar_t *com_timescale = &testCvar;
cvar_t *sv_maxclients = &testCvar;
cvar_t *sv_padPackets = &testCvar;
cvar_t *sv_lanForceRate = &testCvar;

static playerState_t testPlayerState;
static sharedEntity_t testEntities[4];
static entityState_t testSnapshotEntities[16];
static client_t testClient;
static byte testPvs[4];

void Com_Error( int level, const char *format, ... ) {
	va_list arguments;

	(void)level;
	va_start( arguments, format );
	vfprintf( stderr, format, arguments );
	va_end( arguments );
	fputc( '\n', stderr );
	exit( 1 );
}

void Com_Printf( const char *format, ... ) {
	va_list arguments;

	va_start( arguments, format );
	vprintf( format, arguments );
	va_end( arguments );
}

void Com_DPrintf( const char *format, ... ) {
	(void)format;
}

void MSG_Clear( msg_t *msg ) {
	(void)msg;
}

void MSG_Init( msg_t *msg, byte *data, int length ) {
	memset( msg, 0, sizeof( *msg ) );
	msg->data = data;
	msg->maxsize = length;
}

void MSG_WriteBits( msg_t *msg, int value, int bits ) {
	(void)msg;
	(void)value;
	(void)bits;
}

void MSG_WriteByte( msg_t *msg, int value ) {
	(void)msg;
	(void)value;
}

void MSG_WriteLong( msg_t *msg, int value ) {
	(void)msg;
	(void)value;
}

void MSG_WriteData( msg_t *msg, const void *data, int length ) {
	(void)msg;
	(void)data;
	(void)length;
}

void MSG_WriteString( msg_t *msg, const char *value ) {
	(void)msg;
	(void)value;
}

void MSG_WriteDeltaEntity( msg_t *msg, entityState_t *from, entityState_t *to,
	qboolean force ) {
	(void)msg;
	(void)from;
	(void)to;
	(void)force;
}

void MSG_WriteDeltaPlayerstate( msg_t *msg, playerState_t *from, playerState_t *to ) {
	(void)msg;
	(void)from;
	(void)to;
}

void SV_Netchan_Transmit( client_t *client, msg_t *msg ) {
	(void)client;
	(void)msg;
}

int SV_RateMsec( client_t *client ) {
	(void)client;
	return 0;
}

qboolean Sys_IsLANAddress( netadr_t address ) {
	(void)address;
	return qfalse;
}

int CM_PointLeafnum( const vec3_t point ) {
	(void)point;
	return 0;
}

int CM_LeafArea( int leafnum ) {
	(void)leafnum;
	return 0;
}

int CM_LeafCluster( int leafnum ) {
	(void)leafnum;
	return 0;
}

int CM_WriteAreaBits( byte *buffer, int area ) {
	(void)area;
	if ( buffer ) {
		buffer[0] = 0;
	}
	return 1;
}

byte *CM_ClusterPVS( int cluster ) {
	(void)cluster;
	return testPvs;
}

qboolean CM_AreasConnected( int area1, int area2 ) {
	(void)area1;
	(void)area2;
	return qtrue;
}

clipHandle_t CM_InlineModel( int index ) {
	(void)index;
	return 0;
}

void CM_ModelBounds( clipHandle_t model, vec3_t mins, vec3_t maxs ) {
	(void)model;
	mins[0] = -1000.0f;
	mins[1] = -1000.0f;
	mins[2] = -100.0f;
	maxs[0] = 1000.0f;
	maxs[1] = 1000.0f;
	maxs[2] = 500.0f;
}

playerState_t *SV_GameClientNum( int clientNum ) {
	(void)clientNum;
	return &testPlayerState;
}

sharedEntity_t *SV_GentityNum( int entityNum ) {
	return &testEntities[entityNum];
}

svEntity_t *SV_SvEntityForGentity( sharedEntity_t *gEntity ) {
	return &sv.svEntities[gEntity->s.number];
}

#define CHECK( condition ) do { \
	if ( !( condition ) ) { \
		fprintf( stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition ); \
		return 1; \
	} \
} while ( 0 )

static int RunSnapshotScenario( qboolean outsideView ) {
	clientSnapshot_t *frame;
	int entityIndex;

	memset( &sv, 0, sizeof( sv ) );
	memset( &svs, 0, sizeof( svs ) );
	memset( &testClient, 0, sizeof( testClient ) );
	memset( testEntities, 0, sizeof( testEntities ) );
	memset( &testPlayerState, 0, sizeof( testPlayerState ) );
	memset( testSnapshotEntities, 0, sizeof( testSnapshotEntities ) );
	memset( testPvs, 255, sizeof( testPvs ) );

	testCvar.integer = 0;
	testCvar.value = 1.0f;

	sv.state = SS_GAME;
	sv.num_entities = 4;

	svs.clients = &testClient;
	svs.snapshotEntities = testSnapshotEntities;
	svs.numSnapshotEntities = 16;
	svs.nextSnapshotEntities = 0;

	testClient.state = CS_ACTIVE;
	testClient.gentity = &testEntities[0];
	testClient.netchan.outgoingSequence = 1;

	testPlayerState.clientNum = 0;
	testPlayerState.persistant[PERS_TEAM] = TEAM_SPECTATOR;
	testPlayerState.pm_type = PM_SPECTATOR;
	testPlayerState.viewheight = 26;
	testPlayerState.origin[0] = outsideView ? 5000.0f : 0.0f;
	testPlayerState.origin[1] = 0.0f;
	testPlayerState.origin[2] = 0.0f;

	for ( entityIndex = 0; entityIndex < 4; entityIndex++ ) {
		testEntities[entityIndex].s.number = entityIndex;
		testEntities[entityIndex].r.linked = qtrue;
		sv.svEntities[entityIndex].areanum = 0;
		sv.svEntities[entityIndex].areanum2 = -1;
		sv.svEntities[entityIndex].numClusters = 1;
		sv.svEntities[entityIndex].clusternums[0] = entityIndex;
	}

	testEntities[3].r.svFlags = SVF_BROADCAST;

	SV_BuildClientSnapshot( &testClient );

	frame = &testClient.frames[testClient.netchan.outgoingSequence & PACKET_MASK];

	if ( outsideView ) {
		CHECK( frame->num_entities == 1 );
		CHECK( testSnapshotEntities[0].number == 3 );
	} else {
		CHECK( frame->num_entities == 3 );
		CHECK( testSnapshotEntities[0].number == 1 );
		CHECK( testSnapshotEntities[1].number == 2 );
		CHECK( testSnapshotEntities[2].number == 3 );
	}

	return 0;
}

int main( void ) {
	CHECK( RunSnapshotScenario( qfalse ) == 0 );
	CHECK( RunSnapshotScenario( qtrue ) == 0 );
	puts( "sv_snapshot integration tests passed" );
	return 0;
}
