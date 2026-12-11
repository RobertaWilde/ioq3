/*
===========================================================================

Deterministic input/snapshot reconciliation implementation.

The wire format used by the simulation helpers is intentionally compact:

  packet header (15 bytes)
    u8  magic 0x4e
    u8  flags (reserved)
    u32 session
    u32 server epoch the client is acknowledging
    u16 low 16 bits of acknowledged snapshot sequence
    u16 low 16 bits of acknowledged hit id
    u8  input count

  input (7 bytes in the common case)
    u8  sequence delta, or 0xff followed by u32 absolute
    u8  time delta, or 0xff followed by u32 absolute
    3 x signed byte movement
    u8  buttons
    u8  weapon

The engine's normal usercmd delta encoding carries the same stable
commandId with one bit for the common "+1" case, so the production
overhead is smaller than this self-contained test format.

===========================================================================
*/

#include "q_net_sync.h"

#if defined(_MSC_VER)
#include <intrin.h>
static void NSYNC_Lock( volatile int *lock ) {
	while ( _InterlockedExchange( (volatile long *)lock, 1 ) != 0 ) {
		YieldProcessor();
	}
}
static void NSYNC_Unlock( volatile int *lock ) {
	_InterlockedExchange( (volatile long *)lock, 0 );
}
#elif defined(__GNUC__) || defined(__clang__)
static void NSYNC_Lock( volatile int *lock ) {
	while ( __atomic_test_and_set( lock, __ATOMIC_ACQUIRE ) ) {
		while ( __atomic_load_n( lock, __ATOMIC_RELAXED ) ) {
			/* spin */
		}
	}
}
static void NSYNC_Unlock( volatile int *lock ) {
	__atomic_clear( lock, __ATOMIC_RELEASE );
}
#else
static void NSYNC_Lock( volatile int *lock ) {
	while ( *lock ) {
		/* spin */
	}
	*lock = 1;
}
static void NSYNC_Unlock( volatile int *lock ) {
	*lock = 0;
}
#endif

static int NSYNC_Newer( nsync_seq_t a, nsync_seq_t b ) {
	return (int)( a - b ) > 0;
}

static int NSYNC_Newer16( nsync_seq_t a, nsync_seq_t b ) {
	return (int16_t)( (uint16_t)a - (uint16_t)b ) > 0;
}

static void NSYNC_ClearVec( nsync_vec3_t *v ) {
	v->v[0] = v->v[1] = v->v[2] = 0.0f;
}

static void NSYNC_ApplyMovement( nsync_vec3_t *position, const nsync_input_t *input,
	float scale ) {
	position->v[0] += (float)input->move[0] * scale;
	position->v[1] += (float)input->move[1] * scale;
	position->v[2] += (float)input->move[2] * scale;
}

static float NSYNC_Distance( const nsync_vec3_t *a, const nsync_vec3_t *b ) {
	float dx = a->v[0] - b->v[0];
	float dy = a->v[1] - b->v[1];
	float dz = a->v[2] - b->v[2];

	return sqrtf( dx * dx + dy * dy + dz * dz );
}

static void NSYNC_WriteU8( uint8_t **cursor, uint8_t value ) {
	*(*cursor)++ = value;
}

static void NSYNC_WriteU16( uint8_t **cursor, uint16_t value ) {
	*(*cursor)++ = (uint8_t)( value & 0xffu );
	*(*cursor)++ = (uint8_t)( ( value >> 8 ) & 0xffu );
}

static void NSYNC_WriteU32( uint8_t **cursor, uint32_t value ) {
	*(*cursor)++ = (uint8_t)( value & 0xffu );
	*(*cursor)++ = (uint8_t)( ( value >> 8 ) & 0xffu );
	*(*cursor)++ = (uint8_t)( ( value >> 16 ) & 0xffu );
	*(*cursor)++ = (uint8_t)( ( value >> 24 ) & 0xffu );
}

static uint8_t NSYNC_ReadU8( const uint8_t **cursor, const uint8_t *end ) {
	if ( *cursor >= end ) {
		return 0;
	}
	return *(*cursor)++;
}

static uint16_t NSYNC_ReadU16( const uint8_t **cursor, const uint8_t *end ) {
	uint16_t value;

	if ( end - *cursor < 2 ) {
		*cursor = end;
		return 0;
	}
	value = (uint16_t)( *(*cursor)++ );
	value |= (uint16_t)( *(*cursor)++ ) << 8;
	return value;
}

static uint32_t NSYNC_ReadU32( const uint8_t **cursor, const uint8_t *end ) {
	uint32_t value;

	if ( end - *cursor < 4 ) {
		*cursor = end;
		return 0;
	}
	value = (uint32_t)( *(*cursor)++ );
	value |= (uint32_t)( *(*cursor)++ ) << 8;
	value |= (uint32_t)( *(*cursor)++ ) << 16;
	value |= (uint32_t)( *(*cursor)++ ) << 24;
	return value;
}

static int NSYNC_EncodeSize( nsync_seq_t lastSeq, nsync_seq_t lastTime,
	const nsync_input_t *input ) {
	int size = 0;
	uint32_t delta;

	delta = input->seq - lastSeq;
	size += ( delta >= 1 && delta <= 253 ) ? 1 : ( delta <= 65535 ? 3 : 5 );
	delta = input->time_ms - lastTime;
	size += ( delta >= 1 && delta <= 253 ) ? 1 : ( delta <= 65535 ? 3 : 5 );
	size += 3 + 1 + 1;
	return size;
}

void NSYNC_DefaultConfig( nsync_config_t *cfg ) {
	Com_Memset( cfg, 0, sizeof( *cfg ) );
	cfg->reconnect_grace_ms = 5000;
	cfg->reorder_hold_ms = 120;
	cfg->weapon_cooldown_ms = 100;
	cfg->max_inputs_per_packet = 8;
	cfg->max_hits_per_snapshot = 32;
	cfg->bandwidth_limit_percent = 120;
	cfg->bandwidth_credit_bytes = 0;
	cfg->move_scale = 0.01f;
}

static void NSYNC_ClampConfig( nsync_config_t *cfg ) {
	if ( cfg->reconnect_grace_ms < 0 ) {
		cfg->reconnect_grace_ms = 0;
	}
	if ( cfg->reorder_hold_ms < 0 ) {
		cfg->reorder_hold_ms = 0;
	}
	if ( cfg->weapon_cooldown_ms < 0 ) {
		cfg->weapon_cooldown_ms = 0;
	}
	if ( cfg->max_inputs_per_packet < 1 ) {
		cfg->max_inputs_per_packet = 1;
	}
	if ( cfg->max_inputs_per_packet > NSYNC_MAX_PACKET_INPUTS ) {
		cfg->max_inputs_per_packet = NSYNC_MAX_PACKET_INPUTS;
	}
	if ( cfg->max_hits_per_snapshot < 1 ) {
		cfg->max_hits_per_snapshot = 1;
	}
	if ( cfg->max_hits_per_snapshot > NSYNC_MAX_SNAPSHOT_HITS ) {
		cfg->max_hits_per_snapshot = NSYNC_MAX_SNAPSHOT_HITS;
	}
	if ( cfg->bandwidth_limit_percent < 100 ) {
		cfg->bandwidth_limit_percent = 100;
	}
	if ( cfg->bandwidth_credit_bytes < 0 ) {
		cfg->bandwidth_credit_bytes = 0;
	}
	if ( cfg->move_scale == 0.0f ) {
		cfg->move_scale = 0.01f;
	}
}

void NSYNC_ServerInit( nsync_server_t *server, const nsync_config_t *cfg ) {
	Com_Memset( server, 0, sizeof( *server ) );
	if ( cfg ) {
		server->cfg = *cfg;
	} else {
		NSYNC_DefaultConfig( &server->cfg );
	}
	NSYNC_ClampConfig( &server->cfg );
	server->next_epoch = 1;
}

static nsync_server_client_t *NSYNC_FindSession( nsync_server_t *server, uint32_t session ) {
	int i;

	for ( i = 0; i < NSYNC_MAX_CLIENTS; i++ ) {
		if ( server->clients[i].in_use && server->clients[i].session == session ) {
			return &server->clients[i];
		}
	}
	return NULL;
}

static void NSYNC_ResetClient( nsync_server_client_t *client, uint32_t session,
	uint32_t epoch, int64_t now_ms ) {
	Com_Memset( client, 0, sizeof( *client ) );
	client->in_use = 1;
	client->connected = 1;
	client->session = session;
	client->epoch = epoch;
	client->snapshot_seq = 0;
	client->reset_snapshot = 1;
	client->next_hit = 1;
	client->last_packet_ms = now_ms;
}

void NSYNC_ServerExpire( nsync_server_t *server, int64_t now_ms ) {
	int i;

	NSYNC_Lock( &server->lock );
	for ( i = 0; i < NSYNC_MAX_CLIENTS; i++ ) {
		nsync_server_client_t *client = &server->clients[i];
		if ( client->in_use && !client->connected &&
			now_ms - client->disconnected_ms > server->cfg.reconnect_grace_ms ) {
			Com_Memset( client, 0, sizeof( *client ) );
		}
	}
	NSYNC_Unlock( &server->lock );
}

int NSYNC_ServerConnect( nsync_server_t *server, uint32_t session, int64_t now_ms,
	int *handle, int *resumed ) {
	nsync_server_client_t *client;
	int i;
	int victim = -1;
	int64_t oldest = 0;

	if ( !server || !handle || !resumed || session == 0 ) {
		return NSYNC_ERR_ARG;
	}

	NSYNC_Lock( &server->lock );

	for ( i = 0; i < NSYNC_MAX_CLIENTS; i++ ) {
		client = &server->clients[i];
		if ( client->in_use && !client->connected &&
			now_ms - client->disconnected_ms > server->cfg.reconnect_grace_ms ) {
			Com_Memset( client, 0, sizeof( *client ) );
		}
	}

	client = NSYNC_FindSession( server, session );
	if ( client ) {
		*resumed = client->connected ? 1 : 1;
		if ( !client->connected ) {
			client->connected = 1;
			client->disconnected_ms = 0;
			client->stats.reconnects++;
			server->stats.reconnects++;
		}
		*handle = (int)( client - server->clients );
		NSYNC_Unlock( &server->lock );
		return NSYNC_OK;
	}

	for ( i = 0; i < NSYNC_MAX_CLIENTS; i++ ) {
		client = &server->clients[i];
		if ( !client->in_use ) {
			victim = i;
			break;
		}
		if ( !client->connected &&
			( victim < 0 || client->disconnected_ms < oldest ) ) {
			victim = i;
			oldest = client->disconnected_ms;
		}
	}

	if ( victim < 0 ) {
		NSYNC_Unlock( &server->lock );
		return NSYNC_ERR_FULL;
	}

	client = &server->clients[victim];
	NSYNC_ResetClient( client, session, server->next_epoch++, now_ms );
	*handle = victim;
	*resumed = 0;

	NSYNC_Unlock( &server->lock );
	return NSYNC_OK;
}

int NSYNC_ServerDisconnect( nsync_server_t *server, uint32_t session, int64_t now_ms ) {
	nsync_server_client_t *client;

	if ( !server || session == 0 ) {
		return NSYNC_ERR_ARG;
	}

	NSYNC_Lock( &server->lock );
	client = NSYNC_FindSession( server, session );
	if ( !client ) {
		NSYNC_Unlock( &server->lock );
		return NSYNC_ERR_SESSION;
	}
	if ( client->connected ) {
		client->connected = 0;
		client->disconnected_ms = now_ms;
	}
	NSYNC_Unlock( &server->lock );
	return NSYNC_OK;
}

static int NSYNC_PendingIndex( const nsync_server_client_t *client, nsync_seq_t seq ) {
	int i;

	for ( i = 0; i < client->pending_count; i++ ) {
		if ( client->pending[i].seq == seq ) {
			return i;
		}
	}
	return -1;
}

static void NSYNC_RemovePending( nsync_server_client_t *client, int index ) {
	if ( index < 0 || index >= client->pending_count ) {
		return;
	}
	if ( index + 1 < client->pending_count ) {
		memmove( &client->pending[index], &client->pending[index + 1],
			sizeof( client->pending[0] ) * (size_t)( client->pending_count - index - 1 ) );
	}
	client->pending_count--;
}

static void NSYNC_RecordHit( nsync_server_t *server, nsync_server_client_t *client,
	const nsync_input_t *input ) {
	nsync_hit_t *hit;

	hit = &client->hit_ring[client->hit_head];
	hit->id = client->next_hit++;
	hit->input_seq = input->seq;
	hit->position = client->position;
	hit->damage = 1;
	client->hit_head = ( client->hit_head + 1 ) % NSYNC_MAX_HITS;
	if ( client->hit_count < NSYNC_MAX_HITS ) {
		client->hit_count++;
	}
	client->stats.hits_created++;
	server->stats.hits_created++;
}

static void NSYNC_ApplyInput( nsync_server_t *server, nsync_server_client_t *client,
	const nsync_input_t *input ) {
	int fire = ( input->buttons & NSYNC_BUTTON_ATTACK ) != 0;

	NSYNC_ApplyMovement( &client->position, input, server->cfg.move_scale );
	if ( fire &&
		( client->next_hit == 1 ||
		  (int32_t)( input->time_ms - client->last_shot_time ) >= server->cfg.weapon_cooldown_ms ) ) {
		NSYNC_RecordHit( server, client, input );
		client->last_shot_time = input->time_ms;
	}
	client->last_contiguous = input->seq;
	client->stats.inputs_applied++;
	server->stats.inputs_applied++;
}

static void NSYNC_DrainPending( nsync_server_t *server, nsync_server_client_t *client ) {
	int index;
	nsync_seq_t next;

	for ( ;; ) {
		next = client->last_contiguous + 1;
		index = NSYNC_PendingIndex( client, next );
		if ( index < 0 ) {
			break;
		}
		NSYNC_ApplyInput( server, client, &client->pending[index] );
		NSYNC_RemovePending( client, index );
	}
}

int NSYNC_ServerReceivePacket( nsync_server_t *server, const uint8_t *data, int length,
	int64_t now_ms, int *handle ) {
	const uint8_t *cursor;
	const uint8_t *end;
	nsync_server_client_t *client;
	nsync_seq_t lastSeq = 0;
	nsync_seq_t lastTime = 0;
	nsync_seq_t session;
	uint32_t epoch;
	nsync_seq_t ackSnapshot;
	nsync_seq_t ackHit;
	int count;
	int i;
	int index;

	if ( !server || !data || length < 15 ) {
		return NSYNC_ERR_ARG;
	}

	NSYNC_Lock( &server->lock );

	cursor = data;
	end = data + length;
	if ( NSYNC_ReadU8( &cursor, end ) != 0x4e ) {
		NSYNC_Unlock( &server->lock );
		return NSYNC_ERR_FORMAT;
	}
	(void)NSYNC_ReadU8( &cursor, end );	// flags
	session = NSYNC_ReadU32( &cursor, end );
	epoch = NSYNC_ReadU32( &cursor, end );
	ackSnapshot = NSYNC_ReadU16( &cursor, end );
	ackHit = NSYNC_ReadU16( &cursor, end );
	count = NSYNC_ReadU8( &cursor, end );

	client = NSYNC_FindSession( server, session );
	if ( !client ) {
		NSYNC_Unlock( &server->lock );
		return NSYNC_ERR_SESSION;
	}
	client->last_packet_ms = now_ms;
	if ( !client->connected ) {
		client->connected = 1;
		client->disconnected_ms = 0;
		client->stats.reconnects++;
		server->stats.reconnects++;
	}
	if ( epoch != client->epoch ) {
		// A packet from a previous server epoch can still be in flight.
		// It must not update acks or inject input into the new baseline.
		NSYNC_Unlock( &server->lock );
		return NSYNC_OK;
	}
	if ( handle ) {
		*handle = (int)( client - server->clients );
	}

	if ( !NSYNC_Newer16( ackSnapshot, client->snapshot_seq ) &&
		NSYNC_Newer16( ackSnapshot, client->client_ack_snapshot ) ) {
		client->client_ack_snapshot = ackSnapshot;
	}
	if ( !NSYNC_Newer16( ackHit, client->next_hit - 1u ) &&
		NSYNC_Newer16( ackHit, client->client_ack_hit ) ) {
		client->client_ack_hit = ackHit;
	}

	client->stats.input_packets++;
	server->stats.input_packets++;

	for ( i = 0; i < count; i++ ) {
		nsync_input_t input;
		uint8_t delta;

		if ( cursor >= end ) {
			break;
		}
		delta = NSYNC_ReadU8( &cursor, end );
		if ( delta == 0xff ) {
			lastSeq = NSYNC_ReadU32( &cursor, end );
		} else if ( delta == 0xfe ) {
			lastSeq += NSYNC_ReadU16( &cursor, end );
		} else {
			lastSeq += delta;
		}
		delta = NSYNC_ReadU8( &cursor, end );
		if ( delta == 0xff ) {
			lastTime = NSYNC_ReadU32( &cursor, end );
		} else if ( delta == 0xfe ) {
			lastTime += NSYNC_ReadU16( &cursor, end );
		} else {
			lastTime += delta;
		}
		input.seq = lastSeq;
		input.time_ms = lastTime;
		input.move[0] = (signed char)NSYNC_ReadU8( &cursor, end );
		input.move[1] = (signed char)NSYNC_ReadU8( &cursor, end );
		input.move[2] = (signed char)NSYNC_ReadU8( &cursor, end );
		input.buttons = NSYNC_ReadU8( &cursor, end );
		input.weapon = NSYNC_ReadU8( &cursor, end );

		if ( !NSYNC_Newer( input.seq, client->last_contiguous ) ) {
			if ( client->last_contiguous - input.seq < 1024 ) {
				client->stats.inputs_duplicate++;
				server->stats.inputs_duplicate++;
			} else {
				client->stats.inputs_stale++;
				server->stats.inputs_stale++;
			}
			continue;
		}

		index = NSYNC_PendingIndex( client, input.seq );
		if ( index >= 0 ) {
			client->stats.inputs_duplicate++;
			server->stats.inputs_duplicate++;
			continue;
		}

		if ( client->pending_count >= NSYNC_MAX_PENDING_INPUTS ) {
			client->stats.pending_overflow++;
			server->stats.pending_overflow++;
			continue;
		}

		if ( input.seq > client->last_contiguous + 1 ) {
			client->stats.inputs_reordered++;
			server->stats.inputs_reordered++;
		}

		client->pending[client->pending_count++] = input;
		if ( NSYNC_Newer( input.seq, client->high_input ) ) {
			client->high_input = input.seq;
		}
		NSYNC_DrainPending( server, client );
	}

	NSYNC_Unlock( &server->lock );
	return NSYNC_OK;
}

int NSYNC_ServerBuildSnapshot( nsync_server_t *server, int handle,
	nsync_snapshot_t *snapshot, int64_t now_ms ) {
	nsync_server_client_t *client;
	int i;
	int oldest;
	int selected = 0;
	uint64_t bytes;

	if ( !server || !snapshot || handle < 0 || handle >= NSYNC_MAX_CLIENTS ) {
		return NSYNC_ERR_ARG;
	}

	NSYNC_Lock( &server->lock );

	client = &server->clients[handle];
	if ( !client->in_use ) {
		NSYNC_Unlock( &server->lock );
		return NSYNC_ERR_SESSION;
	}

	Com_Memset( snapshot, 0, sizeof( *snapshot ) );
	client->snapshot_seq++;
	if ( client->snapshot_seq == 0 ) {
		client->snapshot_seq++;
	}

	snapshot->session = client->session;
	snapshot->epoch = client->epoch;
	snapshot->snapshot_seq = client->snapshot_seq;
	snapshot->acked_input = client->last_contiguous;
	snapshot->hit_ack = client->client_ack_hit;
	snapshot->server_time_ms = (int)now_ms;
	snapshot->position = client->position;
	snapshot->reset = client->reset_snapshot != 0 &&
		!NSYNC_Newer16( client->client_ack_snapshot, client->reset_snapshot - 1 );

	oldest = ( client->hit_head - client->hit_count + NSYNC_MAX_HITS ) % NSYNC_MAX_HITS;
	for ( i = 0; i < client->hit_count; i++ ) {
		const nsync_hit_t *hit = &client->hit_ring[( oldest + i ) % NSYNC_MAX_HITS];
		if ( !NSYNC_Newer16( hit->id, client->client_ack_hit ) ) {
			continue;
		}
		if ( selected >= server->cfg.max_hits_per_snapshot ) {
			break;
		}
		snapshot->hits[selected++] = *hit;
	}
	snapshot->num_hits = selected;

	bytes = 40u + (uint64_t)selected * 20u;
	client->stats.snapshots_sent++;
	client->stats.bytes_sent += bytes;
	server->stats.snapshots_sent++;
	server->stats.bytes_sent += bytes;

	NSYNC_Unlock( &server->lock );
	return NSYNC_OK;
}

void NSYNC_ServerGetStats( nsync_server_t *server, int handle, nsync_stats_t *stats ) {
	if ( !server || !stats || handle < 0 || handle >= NSYNC_MAX_CLIENTS ) {
		return;
	}
	NSYNC_Lock( &server->lock );
	if ( server->clients[handle].in_use ) {
		*stats = server->clients[handle].stats;
	} else {
		Com_Memset( stats, 0, sizeof( *stats ) );
	}
	NSYNC_Unlock( &server->lock );
}

void NSYNC_ServerGetTotals( nsync_server_t *server, nsync_stats_t *stats ) {
	if ( !server || !stats ) {
		return;
	}
	Com_Memset( stats, 0, sizeof( *stats ) );
	NSYNC_Lock( &server->lock );
	*stats = server->stats;
	NSYNC_Unlock( &server->lock );
}

void NSYNC_ClientInit( nsync_client_t *client, const nsync_config_t *cfg, uint32_t session ) {
	Com_Memset( client, 0, sizeof( *client ) );
	if ( cfg ) {
		client->cfg = *cfg;
	} else {
		NSYNC_DefaultConfig( &client->cfg );
	}
	NSYNC_ClampConfig( &client->cfg );
	client->initialized = 1;
	client->connected = 1;
	client->session = session ? session : 1;
	client->next_input = 1;
	client->next_time_ms = 16;
	NSYNC_ClearVec( &client->position );
}

void NSYNC_ClientReconnect( nsync_client_t *client, int64_t now_ms ) {
	if ( !client ) {
		return;
	}
	NSYNC_Lock( &client->lock );
	client->connected = 1;
	client->last_packet_ms = now_ms;
	client->stats.reconnects++;
	NSYNC_Unlock( &client->lock );
}

int NSYNC_ClientGenerateInput( nsync_client_t *client, const signed char move[3],
	uint8_t buttons, uint8_t weapon, nsync_seq_t time_ms, nsync_input_t *out ) {
	nsync_input_t input;
	nsync_seq_t seq;

	if ( !client || !move ) {
		return NSYNC_ERR_ARG;
	}

	NSYNC_Lock( &client->lock );
	if ( client->pending_count >= NSYNC_MAX_PENDING_INPUTS ) {
		NSYNC_Unlock( &client->lock );
		return NSYNC_ERR_FULL;
	}

	seq = client->next_input++;
	if ( seq == 0 ) {
		seq = client->next_input++;
	}
	input.seq = seq;
	if ( time_ms != 0 ) {
		input.time_ms = time_ms;
		if ( NSYNC_Newer( time_ms, client->next_time_ms ) ) {
			client->next_time_ms = time_ms;
		}
	} else {
		client->next_time_ms += 16;
		input.time_ms = client->next_time_ms;
	}
	input.move[0] = move[0];
	input.move[1] = move[1];
	input.move[2] = move[2];
	input.buttons = buttons;
	input.weapon = weapon;

	client->pending[client->pending_count++] = input;
	NSYNC_ApplyMovement( &client->position, &input, client->cfg.move_scale );
	client->stats.inputs_generated++;

	if ( out ) {
		*out = input;
	}

	NSYNC_Unlock( &client->lock );
	return NSYNC_OK;
}

static int NSYNC_SelectInputs( const nsync_client_t *client, int count,
	nsync_input_t *selected ) {
	int oldest;
	int newest;
	int i;

	if ( count > client->pending_count ) {
		count = client->pending_count;
	}
	if ( count <= 0 ) {
		return 0;
	}
	if ( count >= client->pending_count ) {
		Com_Memcpy( selected, client->pending, sizeof( selected[0] ) * (size_t)count );
		return count;
	}

	// With a backlog, always include both the oldest missing input (to
	// close the sequence gap) and the newest input (fresh redundancy).
	// Trimming to an oldest-only prefix would give every new command a
	// single transmission opportunity and let the backlog grow under loss.
	oldest = ( count + 1 ) / 2;
	newest = count - oldest;
	for ( i = 0; i < oldest; i++ ) {
		selected[i] = client->pending[i];
	}
	for ( i = 0; i < newest; i++ ) {
		selected[oldest + i] = client->pending[client->pending_count - newest + i];
	}
	return count;
}

static int NSYNC_EncodeInputs( const nsync_input_t *inputs, uint8_t *buffer, int capacity,
	int count ) {
	uint8_t temp[NSYNC_MAX_PACKET_INPUTS * 16];
	uint8_t *cursor = temp;
	nsync_seq_t lastSeq = 0;
	nsync_seq_t lastTime = 0;
	int i;

	if ( count > NSYNC_MAX_PACKET_INPUTS ) {
		return -1;
	}

	for ( i = 0; i < count; i++ ) {
		const nsync_input_t *input = &inputs[i];
		nsync_seq_t delta = input->seq - lastSeq;

		if ( delta >= 1 && delta <= 253 ) {
			NSYNC_WriteU8( &cursor, (uint8_t)delta );
		} else if ( delta <= 65535 ) {
			NSYNC_WriteU8( &cursor, 0xfe );
			NSYNC_WriteU16( &cursor, (uint16_t)delta );
		} else {
			NSYNC_WriteU8( &cursor, 0xff );
			NSYNC_WriteU32( &cursor, input->seq );
		}
		lastSeq = input->seq;

		delta = input->time_ms - lastTime;
		if ( delta >= 1 && delta <= 253 ) {
			NSYNC_WriteU8( &cursor, (uint8_t)delta );
		} else if ( delta <= 65535 ) {
			NSYNC_WriteU8( &cursor, 0xfe );
			NSYNC_WriteU16( &cursor, (uint16_t)delta );
		} else {
			NSYNC_WriteU8( &cursor, 0xff );
			NSYNC_WriteU32( &cursor, input->time_ms );
		}
		lastTime = input->time_ms;

		NSYNC_WriteU8( &cursor, (uint8_t)input->move[0] );
		NSYNC_WriteU8( &cursor, (uint8_t)input->move[1] );
		NSYNC_WriteU8( &cursor, (uint8_t)input->move[2] );
		NSYNC_WriteU8( &cursor, input->buttons );
		NSYNC_WriteU8( &cursor, input->weapon );
	}

	(void)capacity;
	Com_Memcpy( buffer, temp, (size_t)( cursor - temp ) );
	return (int)( cursor - temp );
}

int NSYNC_ClientBuildPacket( nsync_client_t *client, uint8_t *buffer, int capacity,
	int64_t now_ms ) {
	uint8_t *cursor;
	uint64_t newInputs;
	uint64_t budget;
	uint64_t projected;
	int count;
	int header = 15;
	int body;
	int total;
	nsync_input_t selected[NSYNC_MAX_PACKET_INPUTS];
	int selectedCount = 0;

	if ( !client || !buffer || capacity < header ) {
		return NSYNC_ERR_ARG;
	}

	NSYNC_Lock( &client->lock );

	newInputs = client->stats.inputs_generated - client->generated_for_baseline;
	// Baseline model: a 20-byte Q3 packet header plus two copies of each
	// 8-byte usercmd (cl_packetdup).  Charging against a single-copy,
	// header-free baseline would starve retransmits exactly when the link
	// needs them.
	client->baseline_bytes += 20u + 16u * newInputs;
	client->generated_for_baseline = client->stats.inputs_generated;
	budget = ( client->baseline_bytes * (uint64_t)client->cfg.bandwidth_limit_percent ) / 100u;
	budget += (uint64_t)client->cfg.bandwidth_credit_bytes;

	count = client->pending_count;
	if ( count > client->cfg.max_inputs_per_packet ) {
		count = client->cfg.max_inputs_per_packet;
	}

	for ( ;; ) {
		body = 0;
		if ( count <= 0 ) {
			selectedCount = 0;
		}
		if ( count > 0 ) {
			nsync_seq_t lastSeq = 0;
			nsync_seq_t lastTime = 0;
			int i;
			selectedCount = NSYNC_SelectInputs( client, count, selected );
			for ( i = 0; i < selectedCount; i++ ) {
				body += NSYNC_EncodeSize( lastSeq, lastTime, &selected[i] );
				lastSeq = selected[i].seq;
				lastTime = selected[i].time_ms;
			}
		}
		total = header + body;
		if ( total <= capacity &&
			client->bytes_sent + (uint64_t)total <= budget ) {
			break;
		}
		if ( count == 0 ) {
			selectedCount = 0;
			break;
		}
		count--;
	}

	total = header;
	cursor = buffer;
	NSYNC_WriteU8( &cursor, 0x4e );
	NSYNC_WriteU8( &cursor, 0 );
	NSYNC_WriteU32( &cursor, client->session );
	NSYNC_WriteU32( &cursor, client->server_epoch );
	NSYNC_WriteU16( &cursor, (uint16_t)client->client_ack_snapshot );
	NSYNC_WriteU16( &cursor, (uint16_t)client->client_ack_hit );
	NSYNC_WriteU8( &cursor, (uint8_t)selectedCount );

	if ( selectedCount > 0 ) {
		body = NSYNC_EncodeInputs( selected, cursor, capacity - header, selectedCount );
		if ( body < 0 ) {
			NSYNC_Unlock( &client->lock );
			return NSYNC_ERR_ARG;
		}
		cursor += body;
		total += body;
	}

	client->bytes_sent += (uint64_t)total;
	client->stats.bytes_sent = client->bytes_sent;
	client->stats.baseline_bytes = client->baseline_bytes;
	client->stats.input_packets++;
	client->last_packet_ms = now_ms;

	projected = client->bytes_sent;
	if ( projected > budget ) {
		client->stats.over_budget_bytes += projected - budget;
	}

	NSYNC_Unlock( &client->lock );
	return total;
}

int NSYNC_ClientReceiveSnapshot( nsync_client_t *client, const nsync_snapshot_t *snapshot,
	int64_t now_ms ) {
	int i;
	int removed;
	nsync_seq_t delivered = 0;
	int epochChanged;
	int hadSnapshot;

	if ( !client || !snapshot || snapshot->session != client->session ) {
		return NSYNC_ERR_ARG;
	}

	NSYNC_Lock( &client->lock );

	hadSnapshot = client->have_snapshot;
	epochChanged = snapshot->epoch != client->server_epoch;
	if ( epochChanged ) {
		client->server_epoch = snapshot->epoch;
		client->have_snapshot = 0;
		client->last_snapshot_seq = 0;
		client->client_ack_snapshot = 0;
		client->client_ack_hit = 0;
	}

	if ( client->have_snapshot &&
		!NSYNC_Newer( snapshot->snapshot_seq, client->last_snapshot_seq ) ) {
		client->stats.snapshots_dropped++;
		NSYNC_Unlock( &client->lock );
		return NSYNC_OK;
	}

	client->have_snapshot = 1;
	client->last_snapshot_seq = snapshot->snapshot_seq;
	client->client_ack_snapshot = snapshot->snapshot_seq;

	if ( epochChanged && hadSnapshot ) {
		client->pending_count = 0;
		client->last_acked_input = snapshot->acked_input;
		client->last_hit_id = 0;
		client->client_ack_hit = 0;
		client->next_input = 1;
	}

	if ( NSYNC_Newer( snapshot->acked_input, client->last_acked_input ) ) {
		client->last_acked_input = snapshot->acked_input;
	}

	removed = 0;
	while ( removed < client->pending_count &&
		!NSYNC_Newer( client->pending[removed].seq, client->last_acked_input ) ) {
		removed++;
	}
	if ( removed > 0 ) {
		if ( removed < client->pending_count ) {
			memmove( &client->pending[0], &client->pending[removed],
				sizeof( client->pending[0] ) * (size_t)( client->pending_count - removed ) );
		}
		client->pending_count -= removed;
	}

	client->position = snapshot->position;
	for ( i = 0; i < client->pending_count; i++ ) {
		NSYNC_ApplyMovement( &client->position, &client->pending[i], client->cfg.move_scale );
	}

	for ( i = 0; i < snapshot->num_hits; i++ ) {
		const nsync_hit_t *hit = &snapshot->hits[i];
		if ( NSYNC_Newer( hit->id, client->last_hit_id ) ) {
			client->last_hit_id = hit->id;
			delivered++;
		} else {
			client->stats.hits_duplicate++;
		}
	}
	client->stats.hits_delivered += delivered;
	if ( delivered ) {
		client->client_ack_hit = client->last_hit_id;
	}

	client->stats.snapshots_received++;
	if ( client->pending_count == 0 &&
		NSYNC_Newer( client->last_acked_input, 0 ) ) {
		float error = NSYNC_Distance( &client->position, &snapshot->position );
		if ( error > client->stats.max_position_error ) {
			client->stats.max_position_error = error;
		}
	}

	(void)now_ms;
	NSYNC_Unlock( &client->lock );
	return NSYNC_OK;
}

void NSYNC_ClientGetStats( nsync_client_t *client, nsync_stats_t *stats ) {
	if ( !client || !stats ) {
		return;
	}
	NSYNC_Lock( &client->lock );
	*stats = client->stats;
	NSYNC_Unlock( &client->lock );
}

float NSYNC_ClientPositionError( nsync_client_t *client, const nsync_vec3_t *authoritative ) {
	float error;

	if ( !client || !authoritative ) {
		return 0.0f;
	}
	NSYNC_Lock( &client->lock );
	error = NSYNC_Distance( &client->position, authoritative );
	NSYNC_Unlock( &client->lock );
	return error;
}
