/*
===========================================================================

Standalone tests for q_net_sync.c and q_idempotent.c.

The suite exercises the production recovery rules with a deterministic
lossy/reordering/reconnecting link:

  * duplicate and out-of-order inputs apply exactly once and in order;
  * duplicate fire inputs create one hit;
  * snapshots reconcile the client position and replay only unacked input;
  * reconnect resumes the exact session and hit-deduplication state;
  * compound faults converge within two seconds;
  * one simulated hour does not diverge;
  * concurrent clients sharing a server do not race.

===========================================================================
*/

#include "../qcommon/q_idempotent.h"
#include "../qcommon/q_net_sync.h"

#include <pthread.h>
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

static uint32_t testRandom = 0x12345678u;

static uint32_t TestRandom( void ) {
	testRandom ^= testRandom << 13;
	testRandom ^= testRandom >> 17;
	testRandom ^= testRandom << 5;
	return testRandom;
}

static int TestChance( int percent ) {
	return (int)( TestRandom() % 100u ) < percent;
}

static void PutU8( uint8_t **cursor, uint8_t value ) {
	*(*cursor)++ = value;
}

static void PutU16( uint8_t **cursor, uint16_t value ) {
	*(*cursor)++ = (uint8_t)( value & 0xffu );
	*(*cursor)++ = (uint8_t)( value >> 8 );
}

static void PutU32( uint8_t **cursor, uint32_t value ) {
	*(*cursor)++ = (uint8_t)( value & 0xffu );
	*(*cursor)++ = (uint8_t)( ( value >> 8 ) & 0xffu );
	*(*cursor)++ = (uint8_t)( ( value >> 16 ) & 0xffu );
	*(*cursor)++ = (uint8_t)( ( value >> 24 ) & 0xffu );
}

static int BuildSingleInputPacket( uint32_t session, uint32_t epoch, const nsync_input_t *input,
	uint8_t *buffer ) {
	uint8_t *cursor = buffer;

	PutU8( &cursor, 0x4e );
	PutU8( &cursor, 0 );
	PutU32( &cursor, session );
	PutU32( &cursor, epoch );
	PutU16( &cursor, 0 );
	PutU16( &cursor, 0 );
	PutU8( &cursor, 1 );
	PutU8( &cursor, 0xff );
	PutU32( &cursor, input->seq );
	PutU8( &cursor, 0xff );
	PutU32( &cursor, input->time_ms );
	PutU8( &cursor, (uint8_t)input->move[0] );
	PutU8( &cursor, (uint8_t)input->move[1] );
	PutU8( &cursor, (uint8_t)input->move[2] );
	PutU8( &cursor, input->buttons );
	PutU8( &cursor, input->weapon );
	return (int)( cursor - buffer );
}

static void TestIdempotentWindow( void ) {
	idempotentWindow_t window;
	idmResult_t result;
	unsigned int id;

	IDM_Clear( &window );
	CHECK( IDM_Classify( &window, 1 ) == IDM_FIRST );
	result.commandTime = 100;
	result.applied = 1;
	IDM_Record( &window, 1, &result );
	CHECK( IDM_Classify( &window, 1 ) == IDM_DUPLICATE );

	IDM_Record( &window, 2, &result );
	IDM_Record( &window, 1, &result );
	CHECK( window.highId == 2 );
	CHECK( IDM_Classify( &window, 1 ) == IDM_DUPLICATE );

	for ( id = 3; id < IDM_WINDOW_BITS + 10; id++ ) {
		IDM_Record( &window, id, &result );
	}
	CHECK( IDM_Classify( &window, 1 ) == IDM_STALE );
	CHECK( IDM_LookupResult( &window, IDM_WINDOW_BITS + 9, &result ) == qtrue );

	IDM_Clear( &window );
	for ( id = 0xfffffff8u; id != 8u; id++ ) {
		IDM_Record( &window, id, &result );
		CHECK( IDM_Classify( &window, id ) == IDM_DUPLICATE );
	}
	CHECK( IDM_Classify( &window, 0xffffffffu ) == IDM_DUPLICATE );
	CHECK( IDM_Classify( &window, 7u ) == IDM_DUPLICATE );
	CHECK( IDM_Classify( &window, 8u ) == IDM_FIRST );
}

static void TestReorderedInputs( void ) {
	nsync_config_t cfg;
	nsync_server_t server;
	nsync_input_t inputs[5];
	uint8_t packet[256];
	int handle;
	int resumed;
	int order[5] = { 3, 1, 5, 2, 4 };
	int i;
	nsync_stats_t stats;

	NSYNC_DefaultConfig( &cfg );
	NSYNC_ServerInit( &server, &cfg );
	CHECK( NSYNC_ServerConnect( &server, 0xa1u, 0, &handle, &resumed ) == NSYNC_OK );
	CHECK( resumed == 0 );

	for ( i = 0; i < 5; i++ ) {
		Com_Memset( &inputs[i], 0, sizeof( inputs[i] ) );
		inputs[i].seq = (nsync_seq_t)( i + 1 );
		inputs[i].time_ms = (nsync_seq_t)( 100 + i * 16 );
		inputs[i].move[0] = 1;
	}

	for ( i = 0; i < 5; i++ ) {
		int index = order[i] - 1;
		int length = BuildSingleInputPacket( 0xa1u, server.clients[handle].epoch,
			&inputs[index], packet );
		CHECK( NSYNC_ServerReceivePacket( &server, packet, length, i, NULL ) == NSYNC_OK );
	}

	NSYNC_ServerGetStats( &server, handle, &stats );
	CHECK( server.clients[handle].last_contiguous == 5 );
	CHECK( stats.inputs_reordered >= 2 );
	CHECK( stats.inputs_duplicate == 0 );
	CHECK( server.clients[handle].position.v[0] > 0.049f );
	CHECK( server.clients[handle].position.v[0] < 0.051f );

	{
		int length = BuildSingleInputPacket( 0xa1u, server.clients[handle].epoch,
			&inputs[2], packet );
		CHECK( NSYNC_ServerReceivePacket( &server, packet, length, 10, NULL ) == NSYNC_OK );
	}
	NSYNC_ServerGetStats( &server, handle, &stats );
	CHECK( stats.inputs_duplicate == 1 );
	CHECK( server.clients[handle].position.v[0] > 0.049f );
}

static void TestDuplicateFire( void ) {
	nsync_config_t cfg;
	nsync_server_t server;
	nsync_input_t input;
	nsync_snapshot_t snapshot;
	uint8_t packet[256];
	int handle;
	int resumed;
	int length;
	int i;
	nsync_stats_t stats;

	NSYNC_DefaultConfig( &cfg );
	NSYNC_ServerInit( &server, &cfg );
	CHECK( NSYNC_ServerConnect( &server, 0xb2u, 0, &handle, &resumed ) == NSYNC_OK );

	Com_Memset( &input, 0, sizeof( input ) );
	input.seq = 1;
	input.time_ms = 100;
	input.move[0] = 1;
	input.buttons = NSYNC_BUTTON_ATTACK;
	length = BuildSingleInputPacket( 0xb2u, server.clients[handle].epoch, &input, packet );
	for ( i = 0; i < 5; i++ ) {
		CHECK( NSYNC_ServerReceivePacket( &server, packet, length, i, NULL ) == NSYNC_OK );
	}

	NSYNC_ServerGetStats( &server, handle, &stats );
	CHECK( stats.hits_created == 1 );
	CHECK( server.clients[handle].position.v[0] > 0.009f );
	CHECK( server.clients[handle].position.v[0] < 0.011f );

	input.seq = 2;
	input.time_ms = 150;
	length = BuildSingleInputPacket( 0xb2u, server.clients[handle].epoch, &input, packet );
	CHECK( NSYNC_ServerReceivePacket( &server, packet, length, 6, NULL ) == NSYNC_OK );
	CHECK( server.clients[handle].stats.hits_created == 1 );

	input.seq = 3;
	input.time_ms = 250;
	length = BuildSingleInputPacket( 0xb2u, server.clients[handle].epoch, &input, packet );
	CHECK( NSYNC_ServerReceivePacket( &server, packet, length, 7, NULL ) == NSYNC_OK );
	CHECK( server.clients[handle].stats.hits_created == 2 );

	CHECK( NSYNC_ServerBuildSnapshot( &server, handle, &snapshot, 8 ) == NSYNC_OK );
	CHECK( snapshot.num_hits == 2 );
	CHECK( snapshot.hits[0].id == 1 );
	CHECK( snapshot.hits[0].input_seq == 1 );
	CHECK( snapshot.hits[1].id == 2 );
	CHECK( snapshot.hits[1].input_seq == 3 );
}

static void TestSnapshotReconcile( void ) {
	nsync_config_t cfg;
	nsync_server_t server;
	nsync_client_t client;
	nsync_snapshot_t snapshot;
	nsync_stats_t stats;
	signed char move[3] = { 1, 0, 0 };
	uint8_t packet[512];
	int handle;
	int resumed;
	int length;
	int i;

	NSYNC_DefaultConfig( &cfg );
	NSYNC_ServerInit( &server, &cfg );
	NSYNC_ClientInit( &client, &cfg, 0xc3u );
	CHECK( NSYNC_ServerConnect( &server, 0xc3u, 0, &handle, &resumed ) == NSYNC_OK );
	client.server_epoch = server.clients[handle].epoch;

	for ( i = 0; i < 5; i++ ) {
		CHECK( NSYNC_ClientGenerateInput( &client, move, 0, 0, (nsync_seq_t)( 100 + i * 16 ), NULL ) == NSYNC_OK );
	}
	length = NSYNC_ClientBuildPacket( &client, packet, sizeof( packet ), 100 );
	CHECK( length > 0 );
	CHECK( NSYNC_ServerReceivePacket( &server, packet, length, 100, NULL ) == NSYNC_OK );
	CHECK( NSYNC_ServerBuildSnapshot( &server, handle, &snapshot, 100 ) == NSYNC_OK );
	CHECK( NSYNC_ClientReceiveSnapshot( &client, &snapshot, 100 ) == NSYNC_OK );
	CHECK( client.last_acked_input == 5 );
	CHECK( NSYNC_ClientPositionError( &client, &server.clients[handle].position ) < 0.001f );

	signed char fastMove[3] = { 2, 0, 0 };
	for ( i = 0; i < 3; i++ ) {
		CHECK( NSYNC_ClientGenerateInput( &client, fastMove, 0, 0, 0, NULL ) == NSYNC_OK );
	}
	CHECK( NSYNC_ServerBuildSnapshot( &server, handle, &snapshot, 116 ) == NSYNC_OK );
	CHECK( NSYNC_ClientReceiveSnapshot( &client, &snapshot, 116 ) == NSYNC_OK );
	CHECK( client.position.v[0] > 0.109f );
	CHECK( client.position.v[0] < 0.111f );

	length = NSYNC_ClientBuildPacket( &client, packet, sizeof( packet ), 132 );
	CHECK( length > 0 );
	CHECK( NSYNC_ServerReceivePacket( &server, packet, length, 132, NULL ) == NSYNC_OK );
	CHECK( NSYNC_ServerBuildSnapshot( &server, handle, &snapshot, 132 ) == NSYNC_OK );
	CHECK( NSYNC_ClientReceiveSnapshot( &client, &snapshot, 132 ) == NSYNC_OK );
	CHECK( client.last_acked_input == client.stats.inputs_generated );
	CHECK( NSYNC_ClientPositionError( &client, &server.clients[handle].position ) < 0.001f );

	NSYNC_ClientGetStats( &client, &stats );
	CHECK( stats.snapshots_received >= 3 );
	CHECK( stats.max_position_error < 0.001f );
}

static void TestReconnectResume( void ) {
	nsync_config_t cfg;
	nsync_server_t server;
	nsync_client_t client;
	nsync_snapshot_t snapshot;
	nsync_stats_t clientStats;
	nsync_stats_t serverStats;
	signed char move[3] = { 1, 0, 0 };
	uint8_t packet[512];
	int handle;
	int resumed;
	int length;
	int i;

	NSYNC_DefaultConfig( &cfg );
	NSYNC_ServerInit( &server, &cfg );
	NSYNC_ClientInit( &client, &cfg, 0xd4u );
	CHECK( NSYNC_ServerConnect( &server, 0xd4u, 0, &handle, &resumed ) == NSYNC_OK );
	client.server_epoch = server.clients[handle].epoch;

	for ( i = 0; i < 3; i++ ) {
		CHECK( NSYNC_ClientGenerateInput( &client, move,
			i == 0 ? NSYNC_BUTTON_ATTACK : 0, 0, (nsync_seq_t)( 100 + i * 16 ), NULL ) == NSYNC_OK );
	}
	length = NSYNC_ClientBuildPacket( &client, packet, sizeof( packet ), 100 );
	CHECK( NSYNC_ServerReceivePacket( &server, packet, length, 100, NULL ) == NSYNC_OK );
	CHECK( NSYNC_ServerBuildSnapshot( &server, handle, &snapshot, 100 ) == NSYNC_OK );
	CHECK( NSYNC_ClientReceiveSnapshot( &client, &snapshot, 100 ) == NSYNC_OK );
	CHECK( client.last_acked_input == 3 );
	CHECK( client.last_hit_id == 1 );

	CHECK( NSYNC_ClientGenerateInput( &client, move, 0, 0, 200, NULL ) == NSYNC_OK );
	CHECK( NSYNC_ClientGenerateInput( &client, move, NSYNC_BUTTON_ATTACK, 0, 300, NULL ) == NSYNC_OK );
	length = NSYNC_ClientBuildPacket( &client, packet, sizeof( packet ), 200 );
	CHECK( NSYNC_ServerReceivePacket( &server, packet, length, 200, NULL ) == NSYNC_OK );
	CHECK( server.clients[handle].stats.hits_created == 2 );

	CHECK( NSYNC_ServerDisconnect( &server, 0xd4u, 1000 ) == NSYNC_OK );
	NSYNC_ClientReconnect( &client, 1050 );
	CHECK( NSYNC_ServerConnect( &server, 0xd4u, 1050, &handle, &resumed ) == NSYNC_OK );
	CHECK( resumed == 1 );

	length = NSYNC_ClientBuildPacket( &client, packet, sizeof( packet ), 1050 );
	CHECK( length > 0 );
	CHECK( NSYNC_ServerReceivePacket( &server, packet, length, 1050, NULL ) == NSYNC_OK );
	CHECK( server.clients[handle].stats.hits_created == 2 );
	CHECK( server.clients[handle].stats.inputs_duplicate >= 2 );

	CHECK( NSYNC_ServerBuildSnapshot( &server, handle, &snapshot, 1050 ) == NSYNC_OK );
	CHECK( snapshot.num_hits == 1 );
	CHECK( snapshot.hits[0].id == 2 );
	CHECK( NSYNC_ClientReceiveSnapshot( &client, &snapshot, 1050 ) == NSYNC_OK );
	CHECK( client.last_hit_id == 2 );
	CHECK( NSYNC_ClientPositionError( &client, &server.clients[handle].position ) < 0.001f );

	NSYNC_ClientGetStats( &client, &clientStats );
	NSYNC_ServerGetStats( &server, handle, &serverStats );
	CHECK( clientStats.reconnects == 1 );
	CHECK( serverStats.reconnects == 1 );
	CHECK( clientStats.hits_delivered == 2 );
	CHECK( serverStats.hits_created == 2 );
}

static void TestExpiredSessionReset( void ) {
	nsync_config_t cfg;
	nsync_server_t server;
	nsync_client_t client;
	nsync_snapshot_t snapshot;
	signed char move[3] = { 1, 0, 0 };
	uint8_t packet[256];
	uint8_t oldPacket[256];
	int oldLength;
	int handle;
	int resumed;
	int length;

	NSYNC_DefaultConfig( &cfg );
	cfg.reconnect_grace_ms = 50;
	NSYNC_ServerInit( &server, &cfg );
	NSYNC_ClientInit( &client, &cfg, 0xe5u );
	CHECK( NSYNC_ServerConnect( &server, 0xe5u, 0, &handle, &resumed ) == NSYNC_OK );
	client.server_epoch = server.clients[handle].epoch;

	CHECK( NSYNC_ClientGenerateInput( &client, move, 0, 0, 100, NULL ) == NSYNC_OK );
	length = NSYNC_ClientBuildPacket( &client, oldPacket, sizeof( oldPacket ), 100 );
	oldLength = length;
	CHECK( NSYNC_ServerReceivePacket( &server, oldPacket, oldLength, 100, NULL ) == NSYNC_OK );
	CHECK( NSYNC_ServerBuildSnapshot( &server, handle, &snapshot, 100 ) == NSYNC_OK );
	CHECK( NSYNC_ClientReceiveSnapshot( &client, &snapshot, 100 ) == NSYNC_OK );

	CHECK( NSYNC_ServerDisconnect( &server, 0xe5u, 120 ) == NSYNC_OK );
	NSYNC_ServerExpire( &server, 200 );
	CHECK( NSYNC_ServerConnect( &server, 0xe5u, 200, &handle, &resumed ) == NSYNC_OK );
	CHECK( resumed == 0 );

	// A packet from the old epoch may still be in flight.  It must not move
	// or create hits in the new baseline.
	CHECK( NSYNC_ServerReceivePacket( &server, oldPacket, oldLength, 200, NULL ) == NSYNC_OK );
	CHECK( server.clients[handle].last_contiguous == 0 );

	CHECK( NSYNC_ServerBuildSnapshot( &server, handle, &snapshot, 200 ) == NSYNC_OK );
	CHECK( snapshot.reset != 0 );
	CHECK( snapshot.acked_input == 0 );
	CHECK( NSYNC_ClientReceiveSnapshot( &client, &snapshot, 200 ) == NSYNC_OK );
	CHECK( client.pending_count == 0 );
	CHECK( client.next_input == 1 );

	CHECK( NSYNC_ClientGenerateInput( &client, move, 0, 0, 300, NULL ) == NSYNC_OK );
	length = NSYNC_ClientBuildPacket( &client, packet, sizeof( packet ), 300 );
	CHECK( NSYNC_ServerReceivePacket( &server, packet, length, 300, NULL ) == NSYNC_OK );
	CHECK( server.clients[handle].last_contiguous == 1 );
	CHECK( NSYNC_ServerBuildSnapshot( &server, handle, &snapshot, 300 ) == NSYNC_OK );
	CHECK( NSYNC_ClientReceiveSnapshot( &client, &snapshot, 300 ) == NSYNC_OK );
	CHECK( NSYNC_ClientPositionError( &client, &server.clients[handle].position ) < 0.001f );
}

static void TestEpochHandshake( void ) {
	nsync_config_t cfg;
	nsync_server_t server;
	nsync_client_t client;
	nsync_snapshot_t snapshot;
	signed char move[3] = { 1, 0, 0 };
	uint8_t packet[256];
	int handle;
	int resumed;
	int length;

	NSYNC_DefaultConfig( &cfg );
	NSYNC_ServerInit( &server, &cfg );
	NSYNC_ClientInit( &client, &cfg, 0x1au );
	CHECK( NSYNC_ServerConnect( &server, 0x1au, 0, &handle, &resumed ) == NSYNC_OK );

	// Until the client sees the first snapshot it does not know the server
	// epoch; the early packet must be ignored but must remain queued client
	// side for replay.
	CHECK( NSYNC_ClientGenerateInput( &client, move, 0, 0, 100, NULL ) == NSYNC_OK );
	length = NSYNC_ClientBuildPacket( &client, packet, sizeof( packet ), 100 );
	CHECK( NSYNC_ServerReceivePacket( &server, packet, length, 100, NULL ) == NSYNC_OK );
	CHECK( server.clients[handle].last_contiguous == 0 );

	CHECK( NSYNC_ServerBuildSnapshot( &server, handle, &snapshot, 100 ) == NSYNC_OK );
	CHECK( NSYNC_ClientReceiveSnapshot( &client, &snapshot, 100 ) == NSYNC_OK );
	CHECK( client.server_epoch == server.clients[handle].epoch );
	CHECK( client.pending_count == 1 );

	length = NSYNC_ClientBuildPacket( &client, packet, sizeof( packet ), 116 );
	CHECK( NSYNC_ServerReceivePacket( &server, packet, length, 116, NULL ) == NSYNC_OK );
	CHECK( server.clients[handle].last_contiguous == 1 );
	CHECK( NSYNC_ServerBuildSnapshot( &server, handle, &snapshot, 116 ) == NSYNC_OK );
	CHECK( NSYNC_ClientReceiveSnapshot( &client, &snapshot, 116 ) == NSYNC_OK );
	CHECK( NSYNC_ClientPositionError( &client, &server.clients[handle].position ) < 0.001f );
}

typedef struct delayedPacket_s {
	uint8_t	data[512];
	int	length;
	int	due;
	int	used;
} delayedPacket_t;

typedef struct delayQueue_s {
	delayedPacket_t	items[64];
} delayQueue_t;

static void QueuePacket( delayQueue_t *queue, const uint8_t *data, int length, int due ) {
	int i;

	for ( i = 0; i < 64; i++ ) {
		if ( !queue->items[i].used ) {
			queue->items[i].used = 1;
			queue->items[i].length = length;
			queue->items[i].due = due;
			Com_Memcpy( queue->items[i].data, data, (size_t)length );
			return;
		}
	}
}

static void FlushDuePackets( nsync_server_t *server, delayQueue_t *queue, int tick,
	int64_t now ) {
	int i;

	for ( i = 0; i < 64; i++ ) {
		if ( queue->items[i].used && queue->items[i].due <= tick ) {
			queue->items[i].used = 0;
			NSYNC_ServerReceivePacket( server, queue->items[i].data,
				queue->items[i].length, now, NULL );
		}
	}
}

static void TestConvergenceUnderCompoundFaults( void ) {
	nsync_config_t cfg;
	nsync_server_t server;
	nsync_client_t client;
	nsync_snapshot_t snapshot;
	nsync_stats_t clientStats;
	nsync_stats_t serverStats;
	signed char move[3] = { 1, 0, 0 };
	uint8_t packet[512];
	delayQueue_t queue;
	int handle;
	int resumed;
	int firstConverged = -1;
	int tick;

	NSYNC_DefaultConfig( &cfg );
	cfg.max_inputs_per_packet = 8;
	NSYNC_ServerInit( &server, &cfg );
	NSYNC_ClientInit( &client, &cfg, 0xf6u );
	Com_Memset( &queue, 0, sizeof( queue ) );
	CHECK( NSYNC_ServerConnect( &server, 0xf6u, 0, &handle, &resumed ) == NSYNC_OK );
	client.server_epoch = server.clients[handle].epoch;

	for ( tick = 0; tick < 150; tick++ ) {
		int64_t now = (int64_t)tick * 20;
		uint8_t buttons = ( tick % 10 == 0 ) ? NSYNC_BUTTON_ATTACK : 0;
		int length;
		int disconnected = tick >= 15 && tick < 35;
		int faulted = tick < 50;

		if ( tick == 15 ) {
			CHECK( NSYNC_ServerDisconnect( &server, 0xf6u, now ) == NSYNC_OK );
		}
		if ( tick == 35 ) {
			NSYNC_ClientReconnect( &client, now );
			CHECK( NSYNC_ServerConnect( &server, 0xf6u, now, &handle, &resumed ) == NSYNC_OK );
		}

		{
			int generated = NSYNC_ClientGenerateInput( &client, move, buttons, 0,
				(nsync_seq_t)( now + 20 ), NULL );
			if ( generated != NSYNC_OK ) {
				printf( "convergence generate failed at tick %d: pending=%d ack=%u generated=%llu "
					"serverLast=%u serverPending=%d bytes=%llu baseline=%llu\n",
					tick, client.pending_count, client.last_acked_input,
					(unsigned long long)client.stats.inputs_generated,
					server.clients[handle].last_contiguous,
					server.clients[handle].pending_count,
					(unsigned long long)client.stats.bytes_sent,
					(unsigned long long)client.stats.baseline_bytes );
				break;
			}
		}
		length = NSYNC_ClientBuildPacket( &client, packet, sizeof( packet ), now );
		CHECK( length > 0 );

		if ( !disconnected ) {
			if ( faulted && TestChance( 60 ) ) {
				/* packet lost */
			} else if ( faulted && TestChance( 20 ) ) {
				QueuePacket( &queue, packet, length, tick + 1 + (int)( TestRandom() % 5 ) );
			} else {
				CHECK( NSYNC_ServerReceivePacket( &server, packet, length, now, NULL ) == NSYNC_OK );
				if ( faulted && TestChance( 10 ) ) {
					CHECK( NSYNC_ServerReceivePacket( &server, packet, length, now, NULL ) == NSYNC_OK );
				}
			}
		}
		FlushDuePackets( &server, &queue, tick, now );

		if ( !disconnected ) {
			CHECK( NSYNC_ServerBuildSnapshot( &server, handle, &snapshot, now ) == NSYNC_OK );
			if ( !faulted || !TestChance( 60 ) ) {
				CHECK( NSYNC_ClientReceiveSnapshot( &client, &snapshot, now ) == NSYNC_OK );
			}
		}

		if ( tick >= 50 && firstConverged < 0 ) {
			NSYNC_ClientGetStats( &client, &clientStats );
			NSYNC_ServerGetStats( &server, handle, &serverStats );
			if ( client.last_acked_input == clientStats.inputs_generated &&
				NSYNC_ClientPositionError( &client, &server.clients[handle].position ) < 0.001f &&
				clientStats.hits_delivered == serverStats.hits_created ) {
				firstConverged = tick;
			}
		}
	}

	CHECK( firstConverged >= 0 );
	CHECK( firstConverged <= 100 );
	NSYNC_ClientGetStats( &client, &clientStats );
	NSYNC_ServerGetStats( &server, handle, &serverStats );
	CHECK( client.last_acked_input == clientStats.inputs_generated );
	CHECK( clientStats.hits_delivered == serverStats.hits_created );
	CHECK( NSYNC_ClientPositionError( &client, &server.clients[handle].position ) < 0.001f );
	printf( "compound-fault convergence: %d ms after fault start\n", firstConverged * 20 );
}

static void TestBandwidthBudget( void ) {
	nsync_config_t cfg;
	nsync_server_t server;
	nsync_client_t client;
	nsync_snapshot_t snapshot;
	nsync_stats_t clientStats;
	nsync_stats_t serverStats;
	signed char move[3] = { 1, 0, 0 };
	uint8_t packet[512];
	delayQueue_t queue;
	int handle;
	int resumed;
	int tick;
	uint64_t baselineTotal;
	uint64_t actualTotal;

	NSYNC_DefaultConfig( &cfg );
	cfg.bandwidth_credit_bytes = 0;
	NSYNC_ServerInit( &server, &cfg );
	NSYNC_ClientInit( &client, &cfg, 0x170u );
	Com_Memset( &queue, 0, sizeof( queue ) );
	CHECK( NSYNC_ServerConnect( &server, 0x170u, 0, &handle, &resumed ) == NSYNC_OK );
	client.server_epoch = server.clients[handle].epoch;

	for ( tick = 0; tick < 6000; tick++ ) {
		int64_t now = (int64_t)tick * 20;
		int length;
		int disconnected = ( tick % 1500 ) >= 1490;

		if ( tick % 1500 == 1490 ) {
			NSYNC_ServerDisconnect( &server, 0x170u, now );
		}
		if ( tick % 1500 == 1495 ) {
			NSYNC_ClientReconnect( &client, now );
			CHECK( NSYNC_ServerConnect( &server, 0x170u, now, &handle, &resumed ) == NSYNC_OK );
		}

		CHECK( NSYNC_ClientGenerateInput( &client, move, 0, 0, (nsync_seq_t)( now + 20 ), NULL ) == NSYNC_OK );
		length = NSYNC_ClientBuildPacket( &client, packet, sizeof( packet ), now );
		CHECK( length > 0 );
		if ( !disconnected ) {
			if ( TestChance( 20 ) ) {
				/* lost */
			} else if ( TestChance( 10 ) ) {
				QueuePacket( &queue, packet, length, tick + 1 + (int)( TestRandom() % 3 ) );
			} else {
				CHECK( NSYNC_ServerReceivePacket( &server, packet, length, now, NULL ) == NSYNC_OK );
				if ( TestChance( 5 ) ) {
					CHECK( NSYNC_ServerReceivePacket( &server, packet, length, now, NULL ) == NSYNC_OK );
				}
			}
		}
		FlushDuePackets( &server, &queue, tick, now );

		if ( !disconnected ) {
			CHECK( NSYNC_ServerBuildSnapshot( &server, handle, &snapshot, now ) == NSYNC_OK );
			if ( !TestChance( 20 ) ) {
				CHECK( NSYNC_ClientReceiveSnapshot( &client, &snapshot, now ) == NSYNC_OK );
			}
		}
	}

	NSYNC_ClientGetStats( &client, &clientStats );
	NSYNC_ServerGetStats( &server, handle, &serverStats );
	baselineTotal = clientStats.baseline_bytes + serverStats.snapshots_sent * 42u;
	actualTotal = clientStats.bytes_sent + serverStats.bytes_sent;
	printf( "bandwidth: baseline=%llu actual=%llu ratio=%.3f\n",
		(unsigned long long)baselineTotal, (unsigned long long)actualTotal,
		(double)actualTotal / (double)baselineTotal );
	CHECK( actualTotal * 10u <= baselineTotal * 12u );
	CHECK( clientStats.over_budget_bytes == 0 );
}

static void TestOneHourEndurance( void ) {
	nsync_config_t cfg;
	nsync_server_t server;
	nsync_client_t clients[4];
	nsync_snapshot_t snapshot;
	delayQueue_t queues[4];
	signed char move[3] = { 1, 0, 0 };
	int handles[4];
	int resumed;
	int tick;
	int c;

	NSYNC_DefaultConfig( &cfg );
	NSYNC_ServerInit( &server, &cfg );
	Com_Memset( queues, 0, sizeof( queues ) );
	for ( c = 0; c < 4; c++ ) {
		NSYNC_ClientInit( &clients[c], &cfg, (uint32_t)( 0x2000u + c ) );
		CHECK( NSYNC_ServerConnect( &server, (uint32_t)( 0x2000u + c ), 0,
			&handles[c], &resumed ) == NSYNC_OK );
		clients[c].server_epoch = server.clients[handles[c]].epoch;
	}

	/* 225,000 ticks at 16 ms is one hour. */
	for ( tick = 0; tick < 225000; tick++ ) {
		int64_t now = (int64_t)tick * 16;
		for ( c = 0; c < 4; c++ ) {
			uint32_t session = (uint32_t)( 0x2000u + c );
			int cycle = tick % 1875;
			int disconnected = cycle >= 1860 && cycle < 1865;
			int length;
			uint8_t packet[512];
			uint8_t buttons = ( tick % 60 == 0 ) ? NSYNC_BUTTON_ATTACK : 0;

			if ( cycle == 1860 ) {
				NSYNC_ServerDisconnect( &server, session, now );
			}
			if ( cycle == 1865 ) {
				NSYNC_ClientReconnect( &clients[c], now );
				NSYNC_ServerConnect( &server, session, now, &handles[c], &resumed );
			}

			CHECK( NSYNC_ClientGenerateInput( &clients[c], move, buttons, 0,
				(nsync_seq_t)( now + 16 ), NULL ) == NSYNC_OK );
			length = NSYNC_ClientBuildPacket( &clients[c], packet, sizeof( packet ), now );
			CHECK( length > 0 );
			if ( !disconnected ) {
				if ( TestChance( 10 ) ) {
					/* lost */
				} else if ( TestChance( 5 ) ) {
					QueuePacket( &queues[c], packet, length, tick + 1 + (int)( TestRandom() % 2 ) );
				} else {
					CHECK( NSYNC_ServerReceivePacket( &server, packet, length, now, NULL ) == NSYNC_OK );
					if ( TestChance( 2 ) ) {
						CHECK( NSYNC_ServerReceivePacket( &server, packet, length, now, NULL ) == NSYNC_OK );
					}
				}
			}
			FlushDuePackets( &server, &queues[c], tick, now );

			if ( !disconnected && ( tick % 2 ) == 0 ) {
				CHECK( NSYNC_ServerBuildSnapshot( &server, handles[c], &snapshot, now ) == NSYNC_OK );
				if ( !TestChance( 10 ) ) {
					CHECK( NSYNC_ClientReceiveSnapshot( &clients[c], &snapshot, now ) == NSYNC_OK );
				}
			}
		}
	}

	/* Clean tail: all outstanding inputs and snapshots must settle. */
	for ( tick = 225000; tick < 225200; tick++ ) {
		int64_t now = (int64_t)tick * 16;
		for ( c = 0; c < 4; c++ ) {
			uint8_t packet[512];
			int length;

			NSYNC_ClientGenerateInput( &clients[c], move, 0, 0,
				(nsync_seq_t)( now + 16 ), NULL );
			length = NSYNC_ClientBuildPacket( &clients[c], packet, sizeof( packet ), now );
			if ( length > 0 ) {
				CHECK( NSYNC_ServerReceivePacket( &server, packet, length, now, NULL ) == NSYNC_OK );
			}
			CHECK( NSYNC_ServerBuildSnapshot( &server, handles[c], &snapshot, now ) == NSYNC_OK );
			CHECK( NSYNC_ClientReceiveSnapshot( &clients[c], &snapshot, now ) == NSYNC_OK );
		}
	}

	for ( c = 0; c < 4; c++ ) {
		nsync_stats_t clientStats;
		nsync_stats_t serverStats;

		NSYNC_ClientGetStats( &clients[c], &clientStats );
		NSYNC_ServerGetStats( &server, handles[c], &serverStats );
		CHECK( clients[c].last_acked_input == clientStats.inputs_generated );
		CHECK( NSYNC_ClientPositionError( &clients[c], &server.clients[handles[c]].position ) < 0.001f );
		CHECK( clientStats.hits_delivered == serverStats.hits_created );
		CHECK( serverStats.pending_overflow == 0 );
	}
	printf( "one-hour endurance: 4 clients, %llu inputs each, converged\n",
		(unsigned long long)clients[0].stats.inputs_generated );
}

typedef struct workerContext_s {
	nsync_server_t	*server;
	uint32_t	session;
	int		iterations;
	int		failures;
} workerContext_t;

static void *ConcurrentWorker( void *argument ) {
	workerContext_t *context = (workerContext_t *)argument;
	nsync_config_t cfg;
	nsync_client_t client;
	nsync_snapshot_t snapshot;
	signed char move[3] = { 1, 0, 0 };
	int handle;
	int resumed;
	int i;

	NSYNC_DefaultConfig( &cfg );
	NSYNC_ClientInit( &client, &cfg, context->session );
	if ( NSYNC_ServerConnect( context->server, context->session, 0, &handle, &resumed ) != NSYNC_OK ) {
		context->failures++;
		return NULL;
	}
	client.server_epoch = context->server->clients[handle].epoch;

	for ( i = 0; i < context->iterations; i++ ) {
		uint8_t packet[256];
		int length;

		if ( NSYNC_ClientGenerateInput( &client, move,
			( i % 50 == 0 ) ? NSYNC_BUTTON_ATTACK : 0, 0, 0, NULL ) != NSYNC_OK ) {
			context->failures++;
			break;
		}
		length = NSYNC_ClientBuildPacket( &client, packet, sizeof( packet ), i );
		if ( length <= 0 ) {
			context->failures++;
			break;
		}
		if ( NSYNC_ServerReceivePacket( context->server, packet, length, i, NULL ) != NSYNC_OK ) {
			context->failures++;
			break;
		}
		if ( ( i % 17 ) == 0 &&
			NSYNC_ServerReceivePacket( context->server, packet, length, i, NULL ) != NSYNC_OK ) {
			context->failures++;
			break;
		}
		if ( NSYNC_ServerBuildSnapshot( context->server, handle, &snapshot, i ) != NSYNC_OK ) {
			context->failures++;
			break;
		}
		if ( NSYNC_ClientReceiveSnapshot( &client, &snapshot, i ) != NSYNC_OK ) {
			context->failures++;
			break;
		}
	}

	if ( NSYNC_ClientPositionError( &client, &context->server->clients[handle].position ) >= 0.001f ) {
		context->failures++;
	}
	if ( client.last_acked_input != client.stats.inputs_generated ) {
		context->failures++;
	}
	return NULL;
}

static void TestConcurrentClients( void ) {
	nsync_config_t cfg;
	nsync_server_t server;
	pthread_t threads[8];
	workerContext_t contexts[8];
	int i;

	NSYNC_DefaultConfig( &cfg );
	NSYNC_ServerInit( &server, &cfg );

	for ( i = 0; i < 8; i++ ) {
		contexts[i].server = &server;
		contexts[i].session = (uint32_t)( 0x5000u + i );
		contexts[i].iterations = 3000;
		contexts[i].failures = 0;
		CHECK( pthread_create( &threads[i], NULL, ConcurrentWorker, &contexts[i] ) == 0 );
	}
	for ( i = 0; i < 8; i++ ) {
		CHECK( pthread_join( threads[i], NULL ) == 0 );
		CHECK( contexts[i].failures == 0 );
	}
}

int main( void ) {
	TestIdempotentWindow();
	TestReorderedInputs();
	TestDuplicateFire();
	TestSnapshotReconcile();
	TestReconnectResume();
	TestEpochHandshake();
	TestExpiredSessionReset();
	TestConvergenceUnderCompoundFaults();
	TestBandwidthBudget();
	TestOneHourEndurance();
	TestConcurrentClients();

	if ( failures ) {
		printf( "%d test(s) failed\n", failures );
		return 1;
	}
	printf( "all network synchronization tests passed\n" );
	return 0;
}
