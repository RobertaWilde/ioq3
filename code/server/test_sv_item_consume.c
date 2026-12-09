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

#define _XOPEN_SOURCE 700

#include "sv_item_consume.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TEST_PLAYERS	100
#define TEST_USES	200
#define RACE_THREADS	100
#define RACE_USES	50

static int s_failures;

#define CHECK(condition) \
	do { \
		if (!(condition)) { \
			fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); \
			s_failures++; \
		} \
	} while (0)

#define CHECK_EQ(actual, expected) \
	do { \
		long long actual_value = (long long)(actual); \
		long long expected_value = (long long)(expected); \
		if (actual_value != expected_value) { \
			fprintf(stderr, "FAIL %s:%d: %s=%lld, expected %lld\n", \
				__FILE__, __LINE__, #actual, actual_value, expected_value); \
			s_failures++; \
		} \
	} while (0)

static svItemConsumeRequest_t make_request(uint32_t player_id,
	uint32_t item_id, int64_t quantity, int64_t timestamp_ms,
	uint64_t sequence, uint64_t session_token)
{
	svItemConsumeRequest_t request;

	memset(&request, 0, sizeof(request));
	request.version = SV_ITEMCONS_REQUEST_VERSION;
	request.player_id = player_id;
	request.item_id = item_id;
	request.quantity = quantity;
	request.timestamp_ms = timestamp_ms;
	request.sequence = sequence;
	request.session_token = session_token;
	return request;
}

static int test_single_and_rejections(void)
{
	const uint32_t player_id = 7;
	const uint64_t token = 0x1122334455667788ull;
	svItemConsumeRequest_t request;
	svItemConsumeStats_t stats;
	svItemConsumeAudit_t audit[SV_ITEMCONS_AUDIT_SIZE];
	int64_t stock;
	int audit_count;
	int result;

	CHECK_EQ(SV_ItemConsume_BeginSession(player_id, token), SV_ITEMCONS_OK);
	CHECK_EQ(SV_ItemConsume_SetStock(player_id, 1, 10), SV_ITEMCONS_OK);

	request = make_request(player_id, 1, 1, 100, 1, token);
	CHECK_EQ(SV_ItemConsume_Use(&request, 100), SV_ITEMCONS_OK);
	CHECK_EQ(SV_ItemConsume_GetStock(player_id, 1), 9);

	/* An exact replay must not consume a second item. */
	CHECK_EQ(SV_ItemConsume_Use(&request, 100),
		SV_ITEMCONS_REJECT_REPLAY);
	CHECK_EQ(SV_ItemConsume_GetStock(player_id, 1), 9);

	/* Equal timestamps are valid for multiple commands in one server frame. */
	request = make_request(player_id, 1, 1, 100, 2, token);
	CHECK_EQ(SV_ItemConsume_Use(&request, 100), SV_ITEMCONS_OK);
	CHECK_EQ(SV_ItemConsume_GetStock(player_id, 1), 8);

	request = make_request(player_id, 1, 1, 50, 3, token);
	CHECK_EQ(SV_ItemConsume_Use(&request, 100),
		SV_ITEMCONS_REJECT_TIMESTAMP_ORDER);

	request = make_request(player_id, 1, 1, 6100, 4, token);
	CHECK_EQ(SV_ItemConsume_Use(&request, 100),
		SV_ITEMCONS_REJECT_TIMESTAMP);

	request = make_request(player_id, 1, 1, -1, 5, token);
	CHECK_EQ(SV_ItemConsume_Use(&request, 100),
		SV_ITEMCONS_REJECT_TIMESTAMP);

	request = make_request(player_id, 1, 1, 100, 6, token + 1);
	CHECK_EQ(SV_ItemConsume_Use(&request, 100),
		SV_ITEMCONS_REJECT_SESSION);

	request = make_request(player_id, 1, 0, 100, 7, token);
	CHECK_EQ(SV_ItemConsume_Use(&request, 100),
		SV_ITEMCONS_REJECT_QUANTITY);

	request = make_request(player_id, 1, -4, 100, 8, token);
	CHECK_EQ(SV_ItemConsume_Use(&request, 100),
		SV_ITEMCONS_REJECT_QUANTITY);

	request = make_request(player_id, 1, SV_ITEMCONS_MAX_QUANTITY + 1,
		100, 9, token);
	CHECK_EQ(SV_ItemConsume_Use(&request, 100),
		SV_ITEMCONS_REJECT_QUANTITY_LIMIT);

	request = make_request(player_id, 999, 1, 100, 10, token);
	CHECK_EQ(SV_ItemConsume_Use(&request, 100),
		SV_ITEMCONS_REJECT_ITEM);

	request = make_request(player_id, 1, 1, 100, 11, token);
	request.version = 99;
	CHECK_EQ(SV_ItemConsume_Use(&request, 100),
		SV_ITEMCONS_REJECT_PROTOCOL);

	request = make_request(999, 1, 1, 100, 12, token);
	CHECK_EQ(SV_ItemConsume_Use(&request, 100),
		SV_ITEMCONS_REJECT_PLAYER);

	request = make_request(player_id, 1, 100, 100, 13, token);
	CHECK_EQ(SV_ItemConsume_Use(&request, 100),
		SV_ITEMCONS_REJECT_INSUFFICIENT_STOCK);
	CHECK_EQ(SV_ItemConsume_GetStock(player_id, 1), 8);

	CHECK_EQ(SV_ItemConsume_Use(NULL, 100),
		SV_ITEMCONS_REJECT_INVALID_ARGUMENT);
	CHECK_EQ(SV_ItemConsume_Authorize(NULL, 100, NULL),
		SV_ITEMCONS_REJECT_INVALID_ARGUMENT);
	CHECK_EQ(SV_ItemConsume_Commit(0), SV_ITEMCONS_REJECT_TICKET);

	stock = SV_ItemConsume_GetStock(999, 1);
	CHECK_EQ(stock, -1);
	CHECK_EQ(SV_ItemConsume_GetStock(player_id, 999), -1);

	SV_ItemConsume_GetStats(player_id, &stats);
	CHECK_EQ(stats.authorized, 2);
	CHECK_EQ(stats.committed, 2);
	CHECK_EQ(stats.rolled_back, 0);
	CHECK_EQ(stats.pending, 0);
	CHECK_EQ(stats.rejected_by_reason[SV_ITEMCONS_REJECT_REPLAY], 1);
	CHECK_EQ(stats.rejected_by_reason[SV_ITEMCONS_REJECT_TIMESTAMP_ORDER], 1);
	CHECK_EQ(stats.rejected_by_reason[SV_ITEMCONS_REJECT_SESSION], 1);

	audit_count = SV_ItemConsume_GetAudit(player_id, audit,
		SV_ITEMCONS_AUDIT_SIZE);
	CHECK(audit_count > 0);
	CHECK(audit_count <= (int)SV_ITEMCONS_AUDIT_SIZE);
	CHECK_EQ(audit[audit_count - 1].result,
		SV_ITEMCONS_REJECT_INSUFFICIENT_STOCK);

	result = SV_ItemConsume_GetAudit(999, audit, SV_ITEMCONS_AUDIT_SIZE);
	CHECK_EQ(result, 0);
	result = SV_ItemConsume_GetGlobalAudit(audit, SV_ITEMCONS_AUDIT_SIZE);
	CHECK(result > 0);

	return 0;
}

static int test_transactions_and_limits(void)
{
	const uint32_t player_id = 9;
	const uint64_t token = 0xabcdef0123456789ull;
	svItemConsumeRequest_t request;
	svItemConsumeStats_t stats;
	uint64_t tickets[SV_ITEMCONS_MAX_PENDING];
	uint64_t ticket;
	uint32_t i;
	int64_t stock;

	CHECK_EQ(SV_ItemConsume_ResetPlayer(player_id), SV_ITEMCONS_OK);
	CHECK_EQ(SV_ItemConsume_BeginSession(player_id, token), SV_ITEMCONS_OK);
	CHECK_EQ(SV_ItemConsume_SetStock(player_id, 2, 100), SV_ITEMCONS_OK);

	request = make_request(player_id, 2, 2, 10, 1, token);
	CHECK_EQ(SV_ItemConsume_Authorize(&request, 10, &ticket), SV_ITEMCONS_OK);
	CHECK_EQ(SV_ItemConsume_GetStock(player_id, 2), 100);
	CHECK_EQ(SV_ItemConsume_GetReserved(player_id, 2), 2);
	CHECK_EQ(SV_ItemConsume_Commit(ticket), SV_ITEMCONS_OK);
	CHECK_EQ(SV_ItemConsume_GetStock(player_id, 2), 98);
	CHECK_EQ(SV_ItemConsume_GetReserved(player_id, 2), 0);
	CHECK_EQ(SV_ItemConsume_Commit(ticket), SV_ITEMCONS_REJECT_TICKET);

	request = make_request(player_id, 2, 3, 11, 2, token);
	CHECK_EQ(SV_ItemConsume_Authorize(&request, 11, &ticket), SV_ITEMCONS_OK);
	CHECK_EQ(SV_ItemConsume_Rollback(ticket), SV_ITEMCONS_OK);
	CHECK_EQ(SV_ItemConsume_GetStock(player_id, 2), 98);
	CHECK_EQ(SV_ItemConsume_GetReserved(player_id, 2), 0);
	CHECK_EQ(SV_ItemConsume_Rollback(ticket), SV_ITEMCONS_REJECT_TICKET);

	request = make_request(player_id, 2, 4, 12, 3, token);
	CHECK_EQ(SV_ItemConsume_Authorize(&request, 12, &ticket), SV_ITEMCONS_OK);
	CHECK_EQ(SV_ItemConsume_SetStock(player_id, 2, 3),
		SV_ITEMCONS_REJECT_STOCK_CONFLICT);
	CHECK_EQ(SV_ItemConsume_GetStock(player_id, 2), 98);
	CHECK_EQ(SV_ItemConsume_Rollback(ticket), SV_ITEMCONS_OK);
	CHECK_EQ(SV_ItemConsume_GetReserved(player_id, 2), 0);

	CHECK_EQ(SV_ItemConsume_SetStock(player_id, 2, -1),
		SV_ITEMCONS_REJECT_INVALID_ARGUMENT);
	CHECK_EQ(SV_ItemConsume_Grant(player_id, 2, -1),
		SV_ITEMCONS_REJECT_INVALID_ARGUMENT);
	CHECK_EQ(SV_ItemConsume_SetStock(player_id, 2, INT64_MAX), SV_ITEMCONS_OK);
	CHECK_EQ(SV_ItemConsume_Grant(player_id, 2, 1),
		SV_ITEMCONS_REJECT_STOCK_CONFLICT);
	CHECK_EQ(SV_ItemConsume_SetStock(player_id, 2, 500), SV_ITEMCONS_OK);

	for (i = 0; i < SV_ITEMCONS_MAX_PENDING; i++) {
		request = make_request(player_id, 2, 1, 20, 10 + i, token);
		CHECK_EQ(SV_ItemConsume_Authorize(&request, 20, &tickets[i]),
			SV_ITEMCONS_OK);
	}
	CHECK_EQ(SV_ItemConsume_GetReserved(player_id, 2),
		SV_ITEMCONS_MAX_PENDING);

	request = make_request(player_id, 2, 1, 20, 100, token);
	CHECK_EQ(SV_ItemConsume_Authorize(&request, 20, &ticket),
		SV_ITEMCONS_REJECT_PENDING_LIMIT);

	SV_ItemConsume_GetStats(player_id, &stats);
	CHECK_EQ(stats.pending, SV_ITEMCONS_MAX_PENDING);
	CHECK_EQ(stats.pending_peak, SV_ITEMCONS_MAX_PENDING);
	CHECK_EQ(stats.rejected_by_reason[SV_ITEMCONS_REJECT_PENDING_LIMIT], 1);

	for (i = 0; i < SV_ITEMCONS_MAX_PENDING; i++) {
		CHECK_EQ(SV_ItemConsume_Commit(tickets[i]), SV_ITEMCONS_OK);
	}
	CHECK_EQ(SV_ItemConsume_GetReserved(player_id, 2), 0);
	CHECK_EQ(SV_ItemConsume_GetStock(player_id, 2),
		500 - SV_ITEMCONS_MAX_PENDING);

	request = make_request(player_id, 2, 2, 30, 101, token);
	CHECK_EQ(SV_ItemConsume_Authorize(&request, 30, &ticket), SV_ITEMCONS_OK);
	CHECK_EQ(SV_ItemConsume_BeginSession(player_id, token + 1), SV_ITEMCONS_OK);
	CHECK_EQ(SV_ItemConsume_GetReserved(player_id, 2), 0);
	CHECK_EQ(SV_ItemConsume_Commit(ticket), SV_ITEMCONS_REJECT_TICKET);

	request = make_request(player_id, 2, 1, 31, 102, token + 1);
	CHECK_EQ(SV_ItemConsume_Use(&request, 31), SV_ITEMCONS_OK);

	SV_ItemConsume_GetStats(player_id, &stats);
	CHECK_EQ(stats.pending, 0);
	CHECK_EQ(stats.rejected_by_reason[SV_ITEMCONS_REJECT_PENDING_LIMIT], 1);
	stock = SV_ItemConsume_GetStock(player_id, 2);
	CHECK(stock >= 0);

	CHECK_EQ(SV_ItemConsume_ResetPlayer(player_id), SV_ITEMCONS_OK);
	CHECK_EQ(SV_ItemConsume_GetStock(player_id, 2), 0);
	CHECK_EQ(SV_ItemConsume_GetReserved(player_id, 2), 0);

	return 0;
}

typedef struct {
	uint32_t player_id;
	uint64_t token;
	int64_t concurrency_time;
} player_thread_arg_t;

static pthread_barrier_t s_start_barrier;

static void *player_worker(void *arg)
{
	player_thread_arg_t *player = (player_thread_arg_t *)arg;
	svItemConsumeRequest_t request;
	uint32_t i;
	int result;

	pthread_barrier_wait(&s_start_barrier);
	for (i = 0; i < TEST_USES; i++) {
		request = make_request(player->player_id, 3, 1,
			(int64_t)i, (uint64_t)i + 1, player->token);
		result = SV_ItemConsume_Use(&request, player->concurrency_time);
		if (result != SV_ITEMCONS_OK) {
			fprintf(stderr, "player %u use %u failed: %d (%s)\n",
				player->player_id, i, result,
				SV_ItemConsume_ResultString(result));
			__sync_fetch_and_add(&s_failures, 1);
			break;
		}
	}
	return NULL;
}

static int test_hundred_player_concurrency(void)
{
	pthread_t threads[TEST_PLAYERS];
	player_thread_arg_t args[TEST_PLAYERS];
	svItemConsumeStats_t stats;
	int64_t stock;
	uint32_t i;

	SV_ItemConsume_ResetAll();
	pthread_barrier_init(&s_start_barrier, NULL, TEST_PLAYERS);

	for (i = 0; i < TEST_PLAYERS; i++) {
		args[i].player_id = i;
		args[i].token = 0x50000000ull + i + 1;
		args[i].concurrency_time = 100000;
		CHECK_EQ(SV_ItemConsume_BeginSession(i, args[i].token), SV_ITEMCONS_OK);
		CHECK_EQ(SV_ItemConsume_SetStock(i, 3, TEST_USES), SV_ITEMCONS_OK);
	}

	for (i = 0; i < TEST_PLAYERS; i++) {
		CHECK_EQ(pthread_create(&threads[i], NULL, player_worker, &args[i]), 0);
	}
	for (i = 0; i < TEST_PLAYERS; i++) {
		pthread_join(threads[i], NULL);
	}
	pthread_barrier_destroy(&s_start_barrier);

	CHECK_EQ(s_failures, 0);
	SV_ItemConsume_GetGlobalStats(&stats);
	CHECK_EQ(stats.authorized, TEST_PLAYERS * TEST_USES);
	CHECK_EQ(stats.committed, TEST_PLAYERS * TEST_USES);
	CHECK_EQ(stats.rolled_back, 0);
	CHECK_EQ(stats.rejected, 0);
	CHECK_EQ(stats.pending, 0);
	for (i = 0; i < TEST_PLAYERS; i++) {
		stock = SV_ItemConsume_GetStock(i, 3);
		CHECK_EQ(stock, 0);
	}

	return 0;
}

static volatile uint64_t s_race_sequence;

static void *race_worker(void *arg)
{
	player_thread_arg_t *player = (player_thread_arg_t *)arg;
	svItemConsumeRequest_t request;
	uint64_t sequence;
	uint32_t i;
	int result;

	pthread_barrier_wait(&s_start_barrier);
	for (i = 0; i < RACE_USES; i++) {
		sequence = __sync_add_and_fetch(&s_race_sequence, 1);
		request = make_request(player->player_id, 4, 1,
			(int64_t)sequence, sequence, player->token);
		result = SV_ItemConsume_Use(&request, player->concurrency_time);
		if (result != SV_ITEMCONS_OK
			&& result != SV_ITEMCONS_REJECT_REPLAY
			&& result != SV_ITEMCONS_REJECT_TIMESTAMP_ORDER
			&& result != SV_ITEMCONS_REJECT_INSUFFICIENT_STOCK) {
			fprintf(stderr, "same-player race returned %d (%s)\n",
				result, SV_ItemConsume_ResultString(result));
			__sync_fetch_and_add(&s_failures, 1);
		}
	}
	return NULL;
}

static int test_same_player_race(void)
{
	const uint32_t player_id = 200;
	const uint64_t token = 0x6000000000000001ull;
	const int64_t initial_stock = 1000;
	pthread_t threads[RACE_THREADS];
	player_thread_arg_t args[RACE_THREADS];
	svItemConsumeStats_t stats;
	int64_t stock;
	int64_t reserved;
	uint32_t i;

	SV_ItemConsume_ResetAll();
	s_race_sequence = 0;
	CHECK_EQ(SV_ItemConsume_BeginSession(player_id, token), SV_ITEMCONS_OK);
	CHECK_EQ(SV_ItemConsume_SetStock(player_id, 4, initial_stock),
		SV_ITEMCONS_OK);
	pthread_barrier_init(&s_start_barrier, NULL, RACE_THREADS);

	for (i = 0; i < RACE_THREADS; i++) {
		args[i].player_id = player_id;
		args[i].token = token;
		args[i].concurrency_time = 100000;
		CHECK_EQ(pthread_create(&threads[i], NULL, race_worker, &args[i]), 0);
	}
	for (i = 0; i < RACE_THREADS; i++) {
		pthread_join(threads[i], NULL);
	}
	pthread_barrier_destroy(&s_start_barrier);

	SV_ItemConsume_GetStats(player_id, &stats);
	stock = SV_ItemConsume_GetStock(player_id, 4);
	reserved = SV_ItemConsume_GetReserved(player_id, 4);
	CHECK_EQ(s_failures, 0);
	CHECK(stats.committed <= (uint64_t)initial_stock);
	CHECK_EQ(stock + stats.committed, initial_stock);
	CHECK(stock >= 0);
	CHECK_EQ(reserved, 0);
	CHECK_EQ(stats.pending, 0);

	return 0;
}

int main(void)
{
	SV_ItemConsume_ResetAll();
	test_single_and_rejections();
	test_transactions_and_limits();
	test_hundred_player_concurrency();
	test_same_player_race();

	if (s_failures != 0) {
		fprintf(stderr, "%d test assertion(s) failed\n", s_failures);
		return EXIT_FAILURE;
	}

	printf("sv_item_consume: all tests passed\n");
	return EXIT_SUCCESS;
}
