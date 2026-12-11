/*
===========================================================================

Deterministic input/snapshot reconciliation for lossy, reordering links.

The module is a small, engine-independent state machine used by the
client and server netcode:

  * every input has a 32-bit monotonic sequence number and a stable
    session id;
  * the server applies each input exactly once and in sequence order,
    holding later inputs in a bounded reorder buffer;
  * snapshots carry the highest contiguous applied input and the hits
    produced since the client last acknowledged a hit;
  * the client discards acknowledged inputs, adopts the authoritative
    state, and replays only unacknowledged inputs;
  * a disconnected session is retained for a grace period so a reconnect
    can resume the exact input window, authoritative position and hit
    deduplication state;
  * packet generation is bounded by a cumulative bandwidth budget.

All public entry points are internally serialized.  A single server may
be shared by several client worker threads; each client owns one client
context.

===========================================================================
*/

#ifndef __Q_NET_SYNC_H__
#define __Q_NET_SYNC_H__

#include "q_shared.h"

#define NSYNC_MAX_CLIENTS				128
#define NSYNC_MAX_PENDING_INPUTS		256
#define NSYNC_MAX_HITS					256
#define NSYNC_MAX_SNAPSHOT_HITS			64
#define NSYNC_MAX_PACKET_INPUTS			16

#define NSYNC_EPSILON					0.01f
#define NSYNC_BUTTON_ATTACK				0x0001

#define NSYNC_OK						0
#define NSYNC_ERR_ARG					(-1)
#define NSYNC_ERR_FULL					(-2)
#define NSYNC_ERR_SESSION				(-3)
#define NSYNC_ERR_GAP					(-4)
#define NSYNC_ERR_FORMAT				(-5)

typedef uint32_t nsync_seq_t;

typedef struct nsyncVec3_s {
	float	v[3];
} nsync_vec3_t;

typedef struct nsyncConfig_s {
	int		reconnect_grace_ms;		// how long a disconnected session is resumable
	int		reorder_hold_ms;		// target time later inputs are held
	int		weapon_cooldown_ms;		// deterministic fire cooldown
	int		max_inputs_per_packet;
	int		max_hits_per_snapshot;
	int		bandwidth_limit_percent;	// 120 means at most 1.2x baseline
	int		bandwidth_credit_bytes;		// initial burst allowance
	float	move_scale;			// units per movement unit
} nsync_config_t;

typedef struct nsyncInput_s {
	nsync_seq_t	seq;			// stable, globally increasing input id
	nsync_seq_t	time_ms;		// client clock, used for deterministic fire
	signed char	move[3];
	uint8_t		buttons;
	uint8_t		weapon;
} nsync_input_t;

typedef struct nsyncHit_s {
	nsync_seq_t	id;			// monotonic hit id within the session
	nsync_seq_t	input_seq;		// input which produced the hit
	nsync_vec3_t	position;
	uint16_t	damage;
} nsync_hit_t;

typedef struct nsyncSnapshot_s {
	nsync_seq_t	session;
	uint32_t	epoch;			// increments when a lost session is recreated
	nsync_seq_t	snapshot_seq;
	nsync_seq_t	acked_input;		// highest contiguous applied input
	nsync_seq_t	hit_ack;		// client's last acknowledged hit
	int		server_time_ms;
	int		reset;			// client must discard old pending inputs
	int		num_hits;
	nsync_vec3_t	position;
	nsync_hit_t	hits[NSYNC_MAX_SNAPSHOT_HITS];
} nsync_snapshot_t;

typedef struct nsyncStats_s {
	uint64_t	input_packets;
	uint64_t	inputs_generated;
	uint64_t	inputs_applied;
	uint64_t	inputs_duplicate;
	uint64_t	inputs_stale;
	uint64_t	inputs_reordered;
	uint64_t	pending_overflow;
	uint64_t	snapshots_sent;
	uint64_t	snapshots_received;
	uint64_t	snapshots_dropped;
	uint64_t	hits_created;
	uint64_t	hits_delivered;
	uint64_t	hits_duplicate;
	uint64_t	reconnects;
	uint64_t	bytes_sent;
	uint64_t	baseline_bytes;
	uint64_t	over_budget_bytes;
	float		max_position_error;
} nsync_stats_t;

typedef struct nsyncServerClient_s {
	int				in_use;
	int				connected;
	uint32_t			session;
	uint32_t			epoch;
	nsync_seq_t			last_contiguous;
	nsync_seq_t			high_input;
	nsync_input_t			pending[NSYNC_MAX_PENDING_INPUTS];
	int				pending_count;
	int64_t				disconnected_ms;
	int64_t				last_packet_ms;
	nsync_vec3_t			position;
	nsync_seq_t			next_hit;
	nsync_seq_t			last_shot_time;
	nsync_hit_t			hit_ring[NSYNC_MAX_HITS];
	int				hit_head;
	int				hit_count;
	nsync_seq_t			snapshot_seq;
	nsync_seq_t			reset_snapshot;
	nsync_seq_t			client_ack_snapshot;
	nsync_seq_t			client_ack_hit;
	nsync_stats_t			stats;
} nsync_server_client_t;

typedef struct nsyncServer_s {
	nsync_config_t			cfg;
	nsync_server_client_t		clients[NSYNC_MAX_CLIENTS];
	uint32_t			next_epoch;
	nsync_stats_t			stats;
	volatile int			lock;
} nsync_server_t;

typedef struct nsyncClient_s {
	nsync_config_t			cfg;
	int				initialized;
	int				connected;
	uint32_t			session;
	nsync_seq_t			next_input;
	nsync_seq_t			next_time_ms;
	nsync_vec3_t			position;
	nsync_input_t			pending[NSYNC_MAX_PENDING_INPUTS];
	int				pending_count;
	nsync_seq_t			last_acked_input;
	nsync_seq_t			last_snapshot_seq;
	nsync_seq_t			last_hit_id;
	nsync_seq_t			client_ack_snapshot;
	nsync_seq_t			client_ack_hit;
	uint32_t			server_epoch;
	int				have_snapshot;
	int64_t				last_packet_ms;
	uint64_t			generated_for_baseline;
	uint64_t			baseline_bytes;
	uint64_t			bytes_sent;
	nsync_stats_t			stats;
	volatile int			lock;
} nsync_client_t;

void NSYNC_DefaultConfig( nsync_config_t *cfg );

void NSYNC_ServerInit( nsync_server_t *server, const nsync_config_t *cfg );
int NSYNC_ServerConnect( nsync_server_t *server, uint32_t session, int64_t now_ms,
	int *handle, int *resumed );
int NSYNC_ServerDisconnect( nsync_server_t *server, uint32_t session, int64_t now_ms );
int NSYNC_ServerReceivePacket( nsync_server_t *server, const uint8_t *data, int length,
	int64_t now_ms, int *handle );
int NSYNC_ServerBuildSnapshot( nsync_server_t *server, int handle,
	nsync_snapshot_t *snapshot, int64_t now_ms );
void NSYNC_ServerExpire( nsync_server_t *server, int64_t now_ms );
void NSYNC_ServerGetStats( nsync_server_t *server, int handle, nsync_stats_t *stats );
void NSYNC_ServerGetTotals( nsync_server_t *server, nsync_stats_t *stats );

void NSYNC_ClientInit( nsync_client_t *client, const nsync_config_t *cfg, uint32_t session );
void NSYNC_ClientReconnect( nsync_client_t *client, int64_t now_ms );
int NSYNC_ClientGenerateInput( nsync_client_t *client, const signed char move[3],
	uint8_t buttons, uint8_t weapon, nsync_seq_t time_ms, nsync_input_t *out );
int NSYNC_ClientBuildPacket( nsync_client_t *client, uint8_t *buffer, int capacity,
	int64_t now_ms );
int NSYNC_ClientReceiveSnapshot( nsync_client_t *client, const nsync_snapshot_t *snapshot,
	int64_t now_ms );
void NSYNC_ClientGetStats( nsync_client_t *client, nsync_stats_t *stats );
float NSYNC_ClientPositionError( nsync_client_t *client, const nsync_vec3_t *authoritative );

#endif // __Q_NET_SYNC_H__
