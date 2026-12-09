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

#include "sv_item_consume.h"

#include <limits.h>
#include <string.h>

#if defined(_WIN32)
#include <windows.h>
#else
#include <pthread.h>
#endif

#define TICKET_PLAYER_BITS	8u
#define TICKET_SLOT_BITS	4u
#define TICKET_GENERATION_BITS	52u
#define TICKET_GENERATION_MASK	((1ull << TICKET_GENERATION_BITS) - 1ull)

#if SV_ITEMCONS_MAX_PLAYERS > (1u << TICKET_PLAYER_BITS)
#error SV_ITEMCONS_MAX_PLAYERS does not fit in a ticket
#endif

#if SV_ITEMCONS_MAX_PENDING > (1u << TICKET_SLOT_BITS)
#error SV_ITEMCONS_MAX_PENDING does not fit in a ticket
#endif

typedef struct {
	uint8_t active;
	uint8_t reserved;
	uint16_t padding;
	uint32_t item_id;
	int64_t quantity;
	uint64_t generation;
} svItemConsumePending_t;

typedef struct {
	uint64_t session_token;

	int64_t stock[SV_ITEMCONS_MAX_ITEMS];
	int64_t reserved[SV_ITEMCONS_MAX_ITEMS];

	svItemConsumePending_t pending[SV_ITEMCONS_MAX_PENDING];
	uint64_t next_generation[SV_ITEMCONS_MAX_PENDING];
	uint32_t pending_count;

	uint64_t last_sequence;
	int64_t last_timestamp_ms;
	uint8_t has_request;

	uint64_t audit_sequence;
	uint32_t audit_head;
	uint32_t audit_count;
	svItemConsumeAudit_t audit[SV_ITEMCONS_AUDIT_SIZE];

	svItemConsumeStats_t stats;
} svItemConsumePlayer_t;

static svItemConsumePlayer_t s_players[SV_ITEMCONS_MAX_PLAYERS];

#if defined(_WIN32)
static SRWLOCK s_player_locks[SV_ITEMCONS_LOCK_STRIPES];
static SRWLOCK s_global_audit_lock = SRWLOCK_INIT;

static void ensure_locks(void)
{
}

static void lock_player(uint32_t player_id)
{
	AcquireSRWLockExclusive(&s_player_locks[player_id % SV_ITEMCONS_LOCK_STRIPES]);
}

static void unlock_player(uint32_t player_id)
{
	ReleaseSRWLockExclusive(&s_player_locks[player_id % SV_ITEMCONS_LOCK_STRIPES]);
}

static void lock_global_audit(void)
{
	AcquireSRWLockExclusive(&s_global_audit_lock);
}

static void unlock_global_audit(void)
{
	ReleaseSRWLockExclusive(&s_global_audit_lock);
}

static void atomic_add64(volatile uint64_t *value, uint64_t amount)
{
	InterlockedExchangeAdd64((volatile LONG64 *)value, (LONG64)amount);
}

static uint64_t atomic_load64(volatile uint64_t *value)
{
	return (uint64_t)InterlockedCompareExchange64((volatile LONG64 *)value, 0, 0);
}
#else
static pthread_mutex_t s_player_locks[SV_ITEMCONS_LOCK_STRIPES];
static pthread_mutex_t s_global_audit_lock;
static pthread_once_t s_lock_once = PTHREAD_ONCE_INIT;

static void init_locks(void)
{
	unsigned int i;

	for (i = 0; i < SV_ITEMCONS_LOCK_STRIPES; i++) {
		pthread_mutex_init(&s_player_locks[i], NULL);
	}
	pthread_mutex_init(&s_global_audit_lock, NULL);
}

static void ensure_locks(void)
{
	pthread_once(&s_lock_once, init_locks);
}

static void lock_player(uint32_t player_id)
{
	ensure_locks();
	pthread_mutex_lock(&s_player_locks[player_id % SV_ITEMCONS_LOCK_STRIPES]);
}

static void unlock_player(uint32_t player_id)
{
	pthread_mutex_unlock(&s_player_locks[player_id % SV_ITEMCONS_LOCK_STRIPES]);
}

static void lock_global_audit(void)
{
	ensure_locks();
	pthread_mutex_lock(&s_global_audit_lock);
}

static void unlock_global_audit(void)
{
	pthread_mutex_unlock(&s_global_audit_lock);
}

static void atomic_add64(volatile uint64_t *value, uint64_t amount)
{
	__sync_fetch_and_add(value, amount);
}

static uint64_t atomic_load64(volatile uint64_t *value)
{
	return __sync_fetch_and_add(value, 0);
}
#endif

static volatile uint64_t s_global_authorized;
static volatile uint64_t s_global_committed;
static volatile uint64_t s_global_rolled_back;
static volatile uint64_t s_global_rejected;
static volatile uint64_t s_global_pending;
static volatile uint64_t s_global_rejected_by_reason[SV_ITEMCONS_REJECT_RESULT_COUNT];

static uint64_t s_global_audit_sequence;
static uint32_t s_global_audit_head;
static uint32_t s_global_audit_count;
static svItemConsumeAudit_t s_global_audit[SV_ITEMCONS_AUDIT_SIZE];

static uint64_t pack_ticket(uint32_t player_id, uint32_t slot, uint64_t generation)
{
	return ((uint64_t)player_id << (TICKET_SLOT_BITS + TICKET_GENERATION_BITS))
		| ((uint64_t)slot << TICKET_GENERATION_BITS)
		| (generation & TICKET_GENERATION_MASK);
}

static uint32_t ticket_player(uint64_t ticket)
{
	return (uint32_t)(ticket >> (TICKET_SLOT_BITS + TICKET_GENERATION_BITS));
}

static uint32_t ticket_slot(uint64_t ticket)
{
	return (uint32_t)((ticket >> TICKET_GENERATION_BITS) & ((1u << TICKET_SLOT_BITS) - 1u));
}

static uint64_t ticket_generation(uint64_t ticket)
{
	return ticket & TICKET_GENERATION_MASK;
}

static uint64_t next_generation(uint64_t generation)
{
	generation++;
	if (generation == 0 || generation > TICKET_GENERATION_MASK) {
		generation = 1;
	}
	return generation;
}

static void add_audit_record_locked(svItemConsumePlayer_t *player,
	const svItemConsumeRequest_t *request, int result)
{
	svItemConsumeAudit_t *entry;
	uint32_t index;

	player->audit_sequence++;
	index = player->audit_head;
	entry = &player->audit[index];

	memset(entry, 0, sizeof(*entry));
	entry->player_id = request->player_id;
	entry->item_id = request->item_id;
	entry->result = (uint32_t)result;
	entry->quantity = request->quantity;
	entry->timestamp_ms = request->timestamp_ms;
	entry->sequence = request->sequence;
	entry->audit_sequence = player->audit_sequence;

	player->audit_head = (index + 1u) % SV_ITEMCONS_AUDIT_SIZE;
	if (player->audit_count < SV_ITEMCONS_AUDIT_SIZE) {
		player->audit_count++;
	}
}

static void record_rejection_locked(svItemConsumePlayer_t *player,
	const svItemConsumeRequest_t *request, int result)
{
	player->stats.rejected++;
	if (result > SV_ITEMCONS_OK && result < SV_ITEMCONS_REJECT_RESULT_COUNT) {
		player->stats.rejected_by_reason[result]++;
	}

	atomic_add64(&s_global_rejected, 1);
	if (result > SV_ITEMCONS_OK && result < SV_ITEMCONS_REJECT_RESULT_COUNT) {
		atomic_add64(&s_global_rejected_by_reason[result], 1);
	}

	add_audit_record_locked(player, request, result);
}

static void record_global_rejection(const svItemConsumeRequest_t *request, int result)
{
	svItemConsumeAudit_t *entry;
	uint32_t index;

	atomic_add64(&s_global_rejected, 1);
	if (result > SV_ITEMCONS_OK && result < SV_ITEMCONS_REJECT_RESULT_COUNT) {
		atomic_add64(&s_global_rejected_by_reason[result], 1);
	}

	lock_global_audit();
	s_global_audit_sequence++;
	index = s_global_audit_head;
	entry = &s_global_audit[index];
	memset(entry, 0, sizeof(*entry));
	if (request) {
		entry->player_id = request->player_id;
		entry->item_id = request->item_id;
		entry->quantity = request->quantity;
		entry->timestamp_ms = request->timestamp_ms;
		entry->sequence = request->sequence;
	}
	entry->result = (uint32_t)result;
	entry->audit_sequence = s_global_audit_sequence;
	s_global_audit_head = (index + 1u) % SV_ITEMCONS_AUDIT_SIZE;
	if (s_global_audit_count < SV_ITEMCONS_AUDIT_SIZE) {
		s_global_audit_count++;
	}
	unlock_global_audit();
}

static int reject_locked(svItemConsumePlayer_t *player,
	const svItemConsumeRequest_t *request, int result)
{
	record_rejection_locked(player, request, result);
	return result;
}

static int validate_static_request(const svItemConsumeRequest_t *request,
	int64_t server_time_ms)
{
	if (!request) {
		return SV_ITEMCONS_REJECT_INVALID_ARGUMENT;
	}
	if (request->version != SV_ITEMCONS_REQUEST_VERSION || request->flags != 0
		|| request->reserved != 0) {
		return SV_ITEMCONS_REJECT_PROTOCOL;
	}
	if (request->player_id >= SV_ITEMCONS_MAX_PLAYERS) {
		return SV_ITEMCONS_REJECT_PLAYER;
	}
	if (request->item_id >= SV_ITEMCONS_MAX_ITEMS) {
		return SV_ITEMCONS_REJECT_ITEM;
	}
	if (request->quantity <= 0) {
		return SV_ITEMCONS_REJECT_QUANTITY;
	}
	if (request->quantity > SV_ITEMCONS_MAX_QUANTITY) {
		return SV_ITEMCONS_REJECT_QUANTITY_LIMIT;
	}
	if (server_time_ms < 0 || request->timestamp_ms < 0) {
		return SV_ITEMCONS_REJECT_TIMESTAMP;
	}
	if (server_time_ms > INT64_MAX - SV_ITEMCONS_MAX_FUTURE_MS
		|| request->timestamp_ms > server_time_ms + SV_ITEMCONS_MAX_FUTURE_MS) {
		return SV_ITEMCONS_REJECT_TIMESTAMP;
	}
	return SV_ITEMCONS_OK;
}

static int authorize_locked(svItemConsumePlayer_t *player,
	const svItemConsumeRequest_t *request, uint64_t *ticket, int commit)
{
	uint32_t slot;
	uint32_t item_id;
	int64_t quantity;
	uint64_t generation;
	uint64_t packed;
	int result;

	if (request->session_token == 0
		|| request->session_token != player->session_token) {
		return reject_locked(player, request, SV_ITEMCONS_REJECT_SESSION);
	}

	if (player->has_request) {
		if (request->timestamp_ms < player->last_timestamp_ms) {
			return reject_locked(player, request, SV_ITEMCONS_REJECT_TIMESTAMP_ORDER);
		}
		if (request->sequence <= player->last_sequence) {
			return reject_locked(player, request, SV_ITEMCONS_REJECT_REPLAY);
		}
	}

	if (!commit && player->pending_count >= SV_ITEMCONS_MAX_PENDING) {
		return reject_locked(player, request, SV_ITEMCONS_REJECT_PENDING_LIMIT);
	}

	item_id = request->item_id;
	quantity = request->quantity;
	if (player->stock[item_id] < player->reserved[item_id]
		|| player->stock[item_id] - player->reserved[item_id] < quantity) {
		return reject_locked(player, request, SV_ITEMCONS_REJECT_INSUFFICIENT_STOCK);
	}

	player->last_sequence = request->sequence;
	player->last_timestamp_ms = request->timestamp_ms;
	player->has_request = 1;
	player->stats.authorized++;
	atomic_add64(&s_global_authorized, 1);

	if (commit) {
		player->stock[item_id] -= quantity;
		player->stats.committed++;
		atomic_add64(&s_global_committed, 1);
		return SV_ITEMCONS_OK;
	}

	for (slot = 0; slot < SV_ITEMCONS_MAX_PENDING; slot++) {
		if (!player->pending[slot].active) {
			break;
		}
	}
	if (slot == SV_ITEMCONS_MAX_PENDING) {
		/* pending_count and the slot bitmap disagreed; do not overrun storage. */
		player->stats.rejected++;
		player->stats.rejected_by_reason[SV_ITEMCONS_REJECT_INVALID_ARGUMENT]++;
		atomic_add64(&s_global_rejected, 1);
		atomic_add64(&s_global_rejected_by_reason[SV_ITEMCONS_REJECT_INVALID_ARGUMENT], 1);
		add_audit_record_locked(player, request, SV_ITEMCONS_REJECT_INVALID_ARGUMENT);
		return SV_ITEMCONS_REJECT_INVALID_ARGUMENT;
	}

	generation = player->next_generation[slot];
	if (generation == 0) {
		generation = 1;
	}
	player->next_generation[slot] = next_generation(generation);

	player->pending[slot].active = 1;
	player->pending[slot].item_id = item_id;
	player->pending[slot].quantity = quantity;
	player->pending[slot].generation = generation;
	player->pending_count++;
	player->reserved[item_id] += quantity;
	player->stats.pending = player->pending_count;
	if (player->stats.pending > player->stats.pending_peak) {
		player->stats.pending_peak = player->stats.pending;
	}
	atomic_add64(&s_global_pending, 1);

	packed = pack_ticket(request->player_id, slot, generation);
	if (ticket) {
		*ticket = packed;
	}

	result = SV_ITEMCONS_OK;
	return result;
}

static int authorize_request(const svItemConsumeRequest_t *request,
	int64_t server_time_ms, uint64_t *ticket, int commit)
{
	svItemConsumePlayer_t *player;
	int result;

	result = validate_static_request(request, server_time_ms);
	if (result != SV_ITEMCONS_OK) {
		if (request && request->player_id < SV_ITEMCONS_MAX_PLAYERS) {
			lock_player(request->player_id);
			record_rejection_locked(&s_players[request->player_id], request, result);
			unlock_player(request->player_id);
		} else {
			record_global_rejection(request, result);
		}
		return result;
	}
	if (!commit && !ticket) {
		lock_player(request->player_id);
		record_rejection_locked(&s_players[request->player_id], request,
			SV_ITEMCONS_REJECT_INVALID_ARGUMENT);
		unlock_player(request->player_id);
		return SV_ITEMCONS_REJECT_INVALID_ARGUMENT;
	}

	player = &s_players[request->player_id];
	lock_player(request->player_id);
	result = authorize_locked(player, request, ticket, commit);
	unlock_player(request->player_id);

	return result;
}

int SV_ItemConsume_Authorize(const svItemConsumeRequest_t *request,
	int64_t server_time_ms, uint64_t *ticket)
{
	return authorize_request(request, server_time_ms, ticket, 0);
}

int SV_ItemConsume_Use(const svItemConsumeRequest_t *request,
	int64_t server_time_ms)
{
	return authorize_request(request, server_time_ms, NULL, 1);
}

static int finish_ticket(uint64_t ticket, int commit)
{
	svItemConsumePlayer_t *player;
	svItemConsumePending_t *pending;
	svItemConsumeRequest_t request;
	uint32_t player_id;
	uint32_t slot;
	uint64_t generation;
	int64_t quantity;
	uint32_t item_id;
	int result;

	player_id = ticket_player(ticket);
	slot = ticket_slot(ticket);
	generation = ticket_generation(ticket);

	memset(&request, 0, sizeof(request));
	request.player_id = player_id;

	if (player_id >= SV_ITEMCONS_MAX_PLAYERS
		|| slot >= SV_ITEMCONS_MAX_PENDING || generation == 0) {
		record_global_rejection(&request, SV_ITEMCONS_REJECT_TICKET);
		return SV_ITEMCONS_REJECT_TICKET;
	}

	player = &s_players[player_id];
	lock_player(player_id);

	pending = &player->pending[slot];
	if (!pending->active || pending->generation != generation) {
		result = reject_locked(player, &request, SV_ITEMCONS_REJECT_TICKET);
		unlock_player(player_id);
		return result;
	}

	item_id = pending->item_id;
	quantity = pending->quantity;

	/* Restore the request fields for a useful audit record. */
	request.item_id = item_id;
	request.quantity = quantity;
	request.timestamp_ms = player->last_timestamp_ms;
	request.sequence = player->last_sequence;

	if (player->reserved[item_id] < quantity
		|| (commit && player->stock[item_id] < quantity)) {
		result = reject_locked(player, &request, SV_ITEMCONS_REJECT_STOCK_CONFLICT);
		unlock_player(player_id);
		return result;
	}

	pending->active = 0;
	player->reserved[item_id] -= quantity;
	if (player->pending_count > 0) {
		player->pending_count--;
	}
	player->stats.pending = player->pending_count;
	atomic_add64(&s_global_pending, (uint64_t)-1);

	if (commit) {
		player->stock[item_id] -= quantity;
		player->stats.committed++;
		atomic_add64(&s_global_committed, 1);
		result = SV_ITEMCONS_OK;
	} else {
		player->stats.rolled_back++;
		atomic_add64(&s_global_rolled_back, 1);
		result = SV_ITEMCONS_OK;
	}

	unlock_player(player_id);
	return result;
}

int SV_ItemConsume_Commit(uint64_t ticket)
{
	return finish_ticket(ticket, 1);
}

int SV_ItemConsume_Rollback(uint64_t ticket)
{
	return finish_ticket(ticket, 0);
}

static void clear_player_state(svItemConsumePlayer_t *player)
{
	memset(player, 0, sizeof(*player));
}

int SV_ItemConsume_ResetPlayer(uint32_t player_id)
{
	svItemConsumePlayer_t *player;
	uint32_t pending;

	if (player_id >= SV_ITEMCONS_MAX_PLAYERS) {
		return SV_ITEMCONS_REJECT_PLAYER;
	}

	lock_player(player_id);
	player = &s_players[player_id];
	pending = player->pending_count;
	clear_player_state(player);
	if (pending != 0) {
		atomic_add64(&s_global_pending, (uint64_t)-(int64_t)pending);
	}
	unlock_player(player_id);
	return SV_ITEMCONS_OK;
}

void SV_ItemConsume_ResetAll(void)
{
	unsigned int i;

	ensure_locks();
	for (i = 0; i < SV_ITEMCONS_LOCK_STRIPES; i++) {
#if defined(_WIN32)
		AcquireSRWLockExclusive(&s_player_locks[i]);
#else
		pthread_mutex_lock(&s_player_locks[i]);
#endif
	}

	memset(s_players, 0, sizeof(s_players));
	s_global_authorized = 0;
	s_global_committed = 0;
	s_global_rolled_back = 0;
	s_global_rejected = 0;
	s_global_pending = 0;
	memset((void *)s_global_rejected_by_reason, 0, sizeof(s_global_rejected_by_reason));
	lock_global_audit();
	s_global_audit_sequence = 0;
	s_global_audit_head = 0;
	s_global_audit_count = 0;
	memset(s_global_audit, 0, sizeof(s_global_audit));
	unlock_global_audit();

	for (i = SV_ITEMCONS_LOCK_STRIPES; i > 0; i--) {
#if defined(_WIN32)
		ReleaseSRWLockExclusive(&s_player_locks[i - 1]);
#else
		pthread_mutex_unlock(&s_player_locks[i - 1]);
#endif
	}
}

int SV_ItemConsume_BeginSession(uint32_t player_id, uint64_t session_token)
{
	svItemConsumePlayer_t *player;
	uint32_t pending;
	uint32_t i;

	if (player_id >= SV_ITEMCONS_MAX_PLAYERS || session_token == 0) {
		return SV_ITEMCONS_REJECT_INVALID_ARGUMENT;
	}

	lock_player(player_id);
	player = &s_players[player_id];
	pending = player->pending_count;

	for (i = 0; i < SV_ITEMCONS_MAX_PENDING; i++) {
		player->pending[i].active = 0;
	}
	memset(player->reserved, 0, sizeof(player->reserved));
	player->pending_count = 0;
	player->last_sequence = 0;
	player->last_timestamp_ms = 0;
	player->has_request = 0;
	player->session_token = session_token;
	player->stats.pending = 0;

	if (pending != 0) {
		atomic_add64(&s_global_pending, (uint64_t)-(int64_t)pending);
	}

	unlock_player(player_id);
	return SV_ITEMCONS_OK;
}

int SV_ItemConsume_SetStock(uint32_t player_id, uint32_t item_id, int64_t stock)
{
	svItemConsumePlayer_t *player;

	if (player_id >= SV_ITEMCONS_MAX_PLAYERS || item_id >= SV_ITEMCONS_MAX_ITEMS
		|| stock < 0) {
		return SV_ITEMCONS_REJECT_INVALID_ARGUMENT;
	}

	lock_player(player_id);
	player = &s_players[player_id];
	if (stock < player->reserved[item_id]) {
		unlock_player(player_id);
		return SV_ITEMCONS_REJECT_STOCK_CONFLICT;
	}
	player->stock[item_id] = stock;
	unlock_player(player_id);
	return SV_ITEMCONS_OK;
}

int SV_ItemConsume_Grant(uint32_t player_id, uint32_t item_id, int64_t quantity)
{
	svItemConsumePlayer_t *player;

	if (player_id >= SV_ITEMCONS_MAX_PLAYERS || item_id >= SV_ITEMCONS_MAX_ITEMS
		|| quantity <= 0) {
		return SV_ITEMCONS_REJECT_INVALID_ARGUMENT;
	}

	lock_player(player_id);
	player = &s_players[player_id];
	if (player->stock[item_id] > INT64_MAX - quantity) {
		unlock_player(player_id);
		return SV_ITEMCONS_REJECT_STOCK_CONFLICT;
	}
	player->stock[item_id] += quantity;
	unlock_player(player_id);
	return SV_ITEMCONS_OK;
}

int64_t SV_ItemConsume_GetStock(uint32_t player_id, uint32_t item_id)
{
	int64_t stock;

	if (player_id >= SV_ITEMCONS_MAX_PLAYERS || item_id >= SV_ITEMCONS_MAX_ITEMS) {
		return -1;
	}

	lock_player(player_id);
	stock = s_players[player_id].stock[item_id];
	unlock_player(player_id);
	return stock;
}

int64_t SV_ItemConsume_GetReserved(uint32_t player_id, uint32_t item_id)
{
	int64_t reserved;

	if (player_id >= SV_ITEMCONS_MAX_PLAYERS || item_id >= SV_ITEMCONS_MAX_ITEMS) {
		return -1;
	}

	lock_player(player_id);
	reserved = s_players[player_id].reserved[item_id];
	unlock_player(player_id);
	return reserved;
}

int SV_ItemConsume_GetAudit(uint32_t player_id, svItemConsumeAudit_t *records,
	uint32_t max_records)
{
	svItemConsumePlayer_t *player;
	uint32_t count;
	uint32_t start;
	uint32_t i;

	if (!records || max_records == 0
		|| player_id >= SV_ITEMCONS_MAX_PLAYERS) {
		return 0;
	}

	lock_player(player_id);
	player = &s_players[player_id];
	count = player->audit_count;
	if (count > max_records) {
		count = max_records;
	}
	start = (player->audit_head + SV_ITEMCONS_AUDIT_SIZE - count)
		% SV_ITEMCONS_AUDIT_SIZE;
	for (i = 0; i < count; i++) {
		records[i] = player->audit[(start + i) % SV_ITEMCONS_AUDIT_SIZE];
	}
	unlock_player(player_id);
	return (int)count;
}

int SV_ItemConsume_GetGlobalAudit(svItemConsumeAudit_t *records,
	uint32_t max_records)
{
	uint32_t count;
	uint32_t start;
	uint32_t i;

	if (!records || max_records == 0) {
		return 0;
	}

	lock_global_audit();
	count = s_global_audit_count;
	if (count > max_records) {
		count = max_records;
	}
	start = (s_global_audit_head + SV_ITEMCONS_AUDIT_SIZE - count)
		% SV_ITEMCONS_AUDIT_SIZE;
	for (i = 0; i < count; i++) {
		records[i] = s_global_audit[(start + i) % SV_ITEMCONS_AUDIT_SIZE];
	}
	unlock_global_audit();
	return (int)count;
}

void SV_ItemConsume_GetStats(uint32_t player_id, svItemConsumeStats_t *stats)
{
	if (!stats) {
		return;
	}
	memset(stats, 0, sizeof(*stats));
	if (player_id >= SV_ITEMCONS_MAX_PLAYERS) {
		return;
	}

	lock_player(player_id);
	*stats = s_players[player_id].stats;
	stats->pending = s_players[player_id].pending_count;
	unlock_player(player_id);
}

void SV_ItemConsume_GetGlobalStats(svItemConsumeStats_t *stats)
{
	unsigned int i;

	if (!stats) {
		return;
	}
	memset(stats, 0, sizeof(*stats));
	stats->authorized = atomic_load64(&s_global_authorized);
	stats->committed = atomic_load64(&s_global_committed);
	stats->rolled_back = atomic_load64(&s_global_rolled_back);
	stats->rejected = atomic_load64(&s_global_rejected);
	stats->pending = atomic_load64(&s_global_pending);
	for (i = 0; i < SV_ITEMCONS_REJECT_RESULT_COUNT; i++) {
		stats->rejected_by_reason[i] = atomic_load64(&s_global_rejected_by_reason[i]);
	}
}

const char *SV_ItemConsume_ResultString(int result)
{
	static const char *const names[SV_ITEMCONS_REJECT_RESULT_COUNT] = {
		"ok",
		"invalid argument",
		"invalid player",
		"session mismatch",
		"protocol mismatch",
		"invalid item",
		"invalid quantity",
		"quantity limit",
		"invalid timestamp",
		"timestamp order",
		"replay",
		"pending limit",
		"insufficient stock",
		"invalid ticket",
		"stock conflict"
	};

	if (result < 0 || result >= SV_ITEMCONS_REJECT_RESULT_COUNT) {
		return "unknown";
	}
	return names[result];
}
