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

#include "server.h"
#include "sv_item_consume.h"
#include "sv_item_consume_server.h"

typedef struct {
	qboolean active;
	qboolean pending;
	uint32_t observed_item;
	uint64_t pending_ticket;
	uint64_t session_token;
} svItemConsumeClient_t;

static svItemConsumeClient_t s_client_state[SV_ITEMCONS_MAX_PLAYERS];
static uint64_t s_session_counter;

static uint64_t new_session_token(int client_num)
{
	uint64_t value;

	value = ((uint64_t)(uint32_t)svs.time << 32)
		^ (++s_session_counter * 0x9e3779b97f4a7c15ull)
		^ ((uint64_t)(uint32_t)(client_num + 1) * 0xbf58476d1ce4e5b9ull);
	value ^= value >> 30;
	value *= 0xbf58476d1ce4e5b9ull;
	value ^= value >> 27;
	value *= 0x94d049bb133111ebull;
	value ^= value >> 31;
	return value ? value : 1;
}

static playerState_t *client_player_state(int client_num)
{
	if (client_num < 0 || client_num >= sv_maxclients->integer
		|| !sv.gameClients || sv.gameClientSize < (int)sizeof(playerState_t)) {
		return NULL;
	}

	return (playerState_t *)((byte *)sv.gameClients
		+ (size_t)client_num * (size_t)sv.gameClientSize);
}

static void sync_observed_item(int client_num, playerState_t *ps)
{
	svItemConsumeClient_t *state;
	int item_index;
	uint32_t item_id;

	state = &s_client_state[client_num];
	item_index = ps->stats[STAT_HOLDABLE_ITEM];
	if (item_index < 0 || item_index >= (int)SV_ITEMCONS_MAX_ITEMS) {
		return;
	}
	item_id = (uint32_t)item_index;
	if (item_id == state->observed_item) {
		return;
	}

	if (state->observed_item < SV_ITEMCONS_MAX_ITEMS) {
		SV_ItemConsume_SetStock((uint32_t)client_num,
			state->observed_item, 0);
	}

	if (item_id < SV_ITEMCONS_MAX_ITEMS) {
		SV_ItemConsume_SetStock((uint32_t)client_num, item_id, 1);
	}
	state->observed_item = item_id;
}

void SV_ItemConsume_ClientEnterWorld(int client_num)
{
	svItemConsumeClient_t *state;

	if (client_num < 0 || client_num >= (int)SV_ITEMCONS_MAX_PLAYERS) {
		return;
	}

	state = &s_client_state[client_num];
	memset(state, 0, sizeof(*state));
	SV_ItemConsume_ResetPlayer((uint32_t)client_num);
	state->session_token = new_session_token(client_num);
	SV_ItemConsume_BeginSession((uint32_t)client_num, state->session_token);
	state->active = qtrue;
}

void SV_ItemConsume_ClientDisconnect(int client_num)
{
	svItemConsumeClient_t *state;
	svItemConsumeStats_t stats;

	if (client_num < 0 || client_num >= (int)SV_ITEMCONS_MAX_PLAYERS) {
		return;
	}

	SV_ItemConsume_GetStats((uint32_t)client_num, &stats);
	if (stats.rejected != 0) {
		Com_Printf("ItemConsume: client %d rejected=%llu replay=%llu "
			"timestamp_order=%llu pending_limit=%llu insufficient=%llu\n",
			client_num,
			(unsigned long long)stats.rejected,
			(unsigned long long)stats.rejected_by_reason[SV_ITEMCONS_REJECT_REPLAY],
			(unsigned long long)stats.rejected_by_reason[SV_ITEMCONS_REJECT_TIMESTAMP_ORDER],
			(unsigned long long)stats.rejected_by_reason[SV_ITEMCONS_REJECT_PENDING_LIMIT],
			(unsigned long long)stats.rejected_by_reason[SV_ITEMCONS_REJECT_INSUFFICIENT_STOCK]);
	}

	state = &s_client_state[client_num];
	if (state->pending) {
		SV_ItemConsume_Rollback(state->pending_ticket);
	}
	memset(state, 0, sizeof(*state));
	SV_ItemConsume_ResetPlayer((uint32_t)client_num);
}

int SV_ItemConsume_BeginClientUse(int client_num, int item_id, int quantity,
	int command_time)
{
	svItemConsumeClient_t *state;
	svItemConsumeRequest_t request;
	playerState_t *ps;
	int result;

	if (client_num < 0 || client_num >= (int)SV_ITEMCONS_MAX_PLAYERS
		|| item_id <= 0 || item_id >= (int)SV_ITEMCONS_MAX_ITEMS
		|| quantity <= 0 || command_time < 0) {
		return SV_ITEMCONS_REJECT_INVALID_ARGUMENT;
	}
	state = &s_client_state[client_num];
	if (!state->active || state->pending) {
		return SV_ITEMCONS_REJECT_TICKET;
	}

	ps = client_player_state(client_num);
	if (!ps || ps->stats[STAT_HOLDABLE_ITEM] != item_id) {
		return SV_ITEMCONS_REJECT_ITEM;
	}
	sync_observed_item(client_num, ps);

	memset(&request, 0, sizeof(request));
	request.version = SV_ITEMCONS_REQUEST_VERSION;
	request.player_id = (uint32_t)client_num;
	request.item_id = (uint32_t)item_id;
	request.quantity = quantity;
	request.timestamp_ms = command_time;
	request.sequence = (uint64_t)(uint32_t)command_time;
	request.session_token = state->session_token;

	result = SV_ItemConsume_Authorize(&request, svs.time,
		&state->pending_ticket);
	if (result != SV_ITEMCONS_OK) {
		return result;
	}

	state->pending = qtrue;
	return SV_ITEMCONS_OK;
}

void SV_ItemConsume_EndClientUse(int client_num, qboolean consumed)
{
	svItemConsumeClient_t *state;
	playerState_t *ps;

	if (client_num < 0 || client_num >= (int)SV_ITEMCONS_MAX_PLAYERS) {
		return;
	}
	state = &s_client_state[client_num];
	if (!state->pending) {
		return;
	}

	if (consumed) {
		SV_ItemConsume_Commit(state->pending_ticket);
	} else {
		SV_ItemConsume_Rollback(state->pending_ticket);
	}
	state->pending = qfalse;
	state->pending_ticket = 0;

	ps = client_player_state(client_num);
	if (ps) {
		sync_observed_item(client_num, ps);
	}
}
