/*
===========================================================================
Standalone tests for the seat reservation core (code/server/sv_seat_core.c).

Build and run:
    cc -O2 -Wall -Wextra -o /tmp/test_sv_seat \
        code/tests/test_sv_seat.c code/server/sv_seat_core.c
    /tmp/test_sv_seat

Covers, case by case:
 - reservation held for the disconnect duration, reconnect reclaims seat
 - reservation expiring exactly at its deadline (now == expiry)
 - reconnecting into a full room (reserved seat protected / released)
 - same account logging in twice (duplicate detection, replace flow)
 - seat closed by the room owner (free / occupied / reserved seats)
 - performance gate: 1000 seats, entry decision well below 0.5 ms
===========================================================================
*/
#define _POSIX_C_SOURCE 199309L

#include "../server/sv_seat_core.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

static int failures = 0;
static int checks = 0;

#define CHECK(cond) do { \
	checks++; \
	if (!(cond)) { \
		failures++; \
		printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
	} \
} while (0)

static double now_ms(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6;
}

/* basic reserve / reclaim / release */
static void test_reserve_and_reclaim(void) {
	svSeatTable_t t;
	int conflict;

	SV_SeatTableInit(&t, 4);

	SV_SeatTableOccupy(&t, 0, "g:A");
	SV_SeatTableReserve(&t, 0, 1000, 5000);	/* reserved until t=6000 */
	CHECK(t.seats[0].state == SV_SEAT_RESERVED);
	CHECK(t.seats[0].reserveExpiry == 6000);
	CHECK(t.seats[0].disconnectTime == 1000);
	CHECK(t.reservedCount == 1);

	/* a stranger cannot take the reserved seat, gets the next free one */
	CHECK(SV_SeatTableDecide(&t, "g:B", 0, 2000, 1, &conflict) == 1);
	SV_SeatTableOccupy(&t, 1, "g:B");

	/* the original occupant gets their own seat back */
	CHECK(SV_SeatTableDecide(&t, "g:A", 0, 2000, 1, &conflict) == 0);
	SV_SeatTableOccupy(&t, 0, "g:A");
	CHECK(t.seats[0].state == SV_SEAT_OCCUPIED);
	CHECK(t.reservedCount == 0);

	/* disconnect again, let it expire: seat is released for anyone */
	SV_SeatTableReserve(&t, 0, 1000, 5000);
	CHECK(SV_SeatTableSweep(&t, 6001) == 1);
	CHECK(t.seats[0].state == SV_SEAT_FREE);
	CHECK(t.freeCount == 3);
	CHECK(SV_SeatTableFind(&t, "g:A") == -1);

	SV_SeatTableFree(&t);
}

/* boundary: reservation expiring exactly at its deadline */
static void test_exact_expiry_boundary(void) {
	svSeatTable_t t;
	int conflict;

	SV_SeatTableInit(&t, 1);
	SV_SeatTableOccupy(&t, 0, "g:A");
	SV_SeatTableReserve(&t, 0, 1000, 5000);	/* valid while now < 6000 */

	/* one ms before expiry: still reserved, reclaim works, strangers kept out */
	CHECK(SV_SeatTableDecide(&t, "g:A", 0, 5999, 1, &conflict) == 0);
	CHECK(SV_SeatTableDecide(&t, "g:B", 0, 5999, 1, &conflict) == SV_SEAT_DECIDE_FULL);
	CHECK(t.seats[0].state == SV_SEAT_RESERVED);

	/* exactly at expiry: the reservation is gone */
	CHECK(SV_SeatTableDecide(&t, "g:B", 0, 6000, 1, &conflict) == 0);
	CHECK(t.seats[0].state == SV_SEAT_FREE);

	/* the old occupant no longer has a claim; room of 1 is taken by B */
	SV_SeatTableOccupy(&t, 0, "g:B");
	CHECK(SV_SeatTableDecide(&t, "g:A", 0, 6000, 1, &conflict) == SV_SEAT_DECIDE_FULL);

	SV_SeatTableFree(&t);
}

/* boundary: reconnecting into a full room */
static void test_reconnect_full_room(void) {
	svSeatTable_t t;
	int conflict;

	SV_SeatTableInit(&t, 3);
	SV_SeatTableOccupy(&t, 0, "g:A");
	SV_SeatTableOccupy(&t, 1, "g:B");
	SV_SeatTableOccupy(&t, 2, "g:C");

	/* A drops: seat 0 reserved, room still "full" for everyone else */
	SV_SeatTableReserve(&t, 0, 1000, 60000);
	CHECK(SV_SeatTableDecide(&t, "g:D", 0, 2000, 1, &conflict) == SV_SEAT_DECIDE_FULL);

	/* A comes back: gets the original seat despite the full room */
	CHECK(SV_SeatTableDecide(&t, "g:A", 0, 2000, 1, &conflict) == 0);
	SV_SeatTableOccupy(&t, 0, "g:A");

	/* A drops again, reservation expires, D takes the seat... */
	SV_SeatTableReserve(&t, 0, 1000, 5000);
	CHECK(SV_SeatTableDecide(&t, "g:D", 0, 7000, 1, &conflict) == 0);
	SV_SeatTableOccupy(&t, 0, "g:D");

	/* ...and now A really has nowhere to go */
	CHECK(SV_SeatTableDecide(&t, "g:A", 0, 7000, 1, &conflict) == SV_SEAT_DECIDE_FULL);

	SV_SeatTableFree(&t);
}

/* boundary: same account logging in from two places */
static void test_duplicate_login(void) {
	svSeatTable_t t;
	int conflict;

	SV_SeatTableInit(&t, 4);
	SV_SeatTableOccupy(&t, 2, "g:A");

	/* second login with the same account is detected... */
	conflict = -1;
	CHECK(SV_SeatTableDecide(&t, "g:A", 0, 1000, 1, &conflict) == SV_SEAT_DECIDE_DUPLICATE);
	CHECK(conflict == 2);

	/* ...unless the identity is not account-proof (shared IP, no guid) */
	CHECK(SV_SeatTableDecide(&t, "g:A", 0, 1000, 0, &conflict) == 0);

	/* replace flow: old connection dropped (seat reserved), the new
	 * login moves back into the original seat */
	SV_SeatTableReserve(&t, 2, 1000, 60000);
	CHECK(SV_SeatTableDecide(&t, "g:A", 0, 1001, 1, &conflict) == 2);

	/* a different account is unaffected */
	CHECK(SV_SeatTableDecide(&t, "g:B", 0, 1001, 1, &conflict) == 0);

	SV_SeatTableFree(&t);
}

/* boundary: seat closed by the room owner */
static void test_closed_seat(void) {
	svSeatTable_t t;
	int conflict;

	SV_SeatTableInit(&t, 2);

	/* closing a free seat removes it from the pool */
	CHECK(SV_SeatTableClose(&t, 0) == SV_SEAT_FREE);
	CHECK(SV_SeatTableDecide(&t, "g:A", 0, 0, 1, &conflict) == 1);
	SV_SeatTableOccupy(&t, 1, "g:A");
	CHECK(SV_SeatTableDecide(&t, "g:B", 0, 0, 1, &conflict) == SV_SEAT_DECIDE_FULL);

	/* reopening makes it usable again */
	SV_SeatTableOpen(&t, 0);
	CHECK(SV_SeatTableDecide(&t, "g:B", 0, 0, 1, &conflict) == 0);

	/* closing an occupied seat: occupant identity is forgotten,
	 * no reservation is left behind */
	SV_SeatTableOccupy(&t, 0, "g:B");
	CHECK(SV_SeatTableClose(&t, 0) == SV_SEAT_OCCUPIED);
	CHECK(SV_SeatTableFind(&t, "g:B") == -1);
	CHECK(SV_SeatTableDecide(&t, "g:B", 0, 0, 1, &conflict) == SV_SEAT_DECIDE_FULL);

	/* closing a reserved seat destroys the reservation */
	SV_SeatTableOpen(&t, 0);
	SV_SeatTableOccupy(&t, 0, "g:C");
	SV_SeatTableReserve(&t, 0, 1000, 60000);
	CHECK(SV_SeatTableClose(&t, 0) == SV_SEAT_RESERVED);
	CHECK(t.reservedCount == 0);
	CHECK(SV_SeatTableDecide(&t, "g:C", 0, 1001, 1, &conflict) == SV_SEAT_DECIDE_FULL);

	/* bookkeeping: everything still adds up */
	CHECK(t.freeCount == 0);
	SV_SeatTableOpen(&t, 0);
	CHECK(t.freeCount == 1);

	SV_SeatTableFree(&t);
}

/* private slots (startIndex) and resize */
static void test_startindex_and_resize(void) {
	svSeatTable_t t;
	int conflict;

	SV_SeatTableInit(&t, 4);

	/* without the private password the first two seats are off limits */
	CHECK(SV_SeatTableDecide(&t, "g:A", 2, 0, 1, &conflict) == 2);
	SV_SeatTableOccupy(&t, 2, "g:A");
	SV_SeatTableOccupy(&t, 3, "g:B");
	CHECK(SV_SeatTableDecide(&t, "g:C", 2, 0, 1, &conflict) == SV_SEAT_DECIDE_FULL);
	CHECK(SV_SeatTableDecide(&t, "g:C", 0, 0, 1, &conflict) == 0);

	/* an expired reservation past startIndex is released even while
	 * free seats exist below startIndex */
	SV_SeatTableReserve(&t, 3, 1000, 5000);
	CHECK(SV_SeatTableDecide(&t, "g:D", 2, 6000, 1, &conflict) == 3);
	CHECK(t.seats[3].state == SV_SEAT_FREE);

	/* grow: states and reservations survive, new seats are free */
	SV_SeatTableOccupy(&t, 3, "g:B");
	SV_SeatTableReserve(&t, 3, 1000, 60000);
	CHECK(SV_SeatTableResize(&t, 8) == 1);
	CHECK(t.numSeats == 8);
	CHECK(t.seats[3].state == SV_SEAT_RESERVED);
	CHECK(SV_SeatTableFind(&t, "g:B") == 3);
	CHECK(t.freeCount == 6);
	CHECK(t.reservedCount == 1);

	/* shrink: seats past the new limit are dropped */
	CHECK(SV_SeatTableResize(&t, 3) == 1);
	CHECK(t.numSeats == 3);
	CHECK(t.freeCount == 2);
	CHECK(t.reservedCount == 0);

	SV_SeatTableFree(&t);
}

/* performance gate: 1000 seats, decision must stay below 0.5 ms */
#define PERF_SEATS		1000
#define PERF_ITERATIONS	10000
#define PERF_BUDGET_MS	0.5

static volatile int perf_sink;

static void bench_decide(const char *label, svSeatTable_t *t, const char *id,
						 int startIndex, int now) {
	double start, elapsed, perCall;
	int i, conflict;

	start = now_ms();
	for (i = 0; i < PERF_ITERATIONS; i++) {
		perf_sink = SV_SeatTableDecide(t, id, startIndex, now, 1, &conflict);
	}
	elapsed = now_ms() - start;
	perCall = elapsed / PERF_ITERATIONS * 1000.0;	/* microseconds */
	printf("perf %-30s %8.2f us/decision (budget 500 us)\n", label, perCall);
	CHECK(perCall < PERF_BUDGET_MS * 1000.0);
}

static void test_performance(void) {
	svSeatTable_t t;
	char id[SV_SEAT_ID_LEN];
	int i, conflict;
	double start, elapsed;

	SV_SeatTableInit(&t, PERF_SEATS);
	for (i = 0; i < PERF_SEATS; i++) {
		snprintf(id, sizeof(id), "g:player-%d", i);
		SV_SeatTableOccupy(&t, i, id);
	}

	/* reclaim: hash hit on a reserved seat */
	SV_SeatTableReserve(&t, 500, 0, 3600000);
	bench_decide("reclaim reserved (hash hit)", &t, "g:player-500", 0, 1000);

	/* duplicate detection: hash hit on an occupied seat */
	bench_decide("duplicate login (hash hit)", &t, "g:player-250", 0, 1000);

	/* full room: every seat occupied, decision scans the whole table */
	SV_SeatTableRelease(&t, 500);
	SV_SeatTableOccupy(&t, 500, "g:player-500");
	bench_decide("full room (full scan)", &t, "g:stranger", 0, 1000);

	/* nearly full: single free seat at the far end of the table */
	SV_SeatTableRelease(&t, 999);
	bench_decide("last free seat (full scan)", &t, "g:stranger", 0, 1000);
	SV_SeatTableOccupy(&t, 999, "g:player-999");

	/* full room with 1000 expired reservations: one sweep, then decide */
	for (i = 0; i < PERF_SEATS; i++) {
		SV_SeatTableReserve(&t, i, 0, 5000);
	}
	conflict = -1;
	start = now_ms();
	perf_sink = SV_SeatTableDecide(&t, "g:stranger", 0, 6000, 1, &conflict);
	elapsed = now_ms() - start;
	printf("perf %-30s %8.2f us/decision (budget 500 us)\n",
		   "sweep 1000 expired + decide", elapsed * 1000.0);
	CHECK(perf_sink == 0);
	CHECK(elapsed < PERF_BUDGET_MS);

	SV_SeatTableFree(&t);
}

int main(void) {
	test_reserve_and_reclaim();
	test_exact_expiry_boundary();
	test_reconnect_full_room();
	test_duplicate_login();
	test_closed_seat();
	test_startindex_and_resize();
	test_performance();

	printf("%d checks, %d failures\n", checks, failures);
	return failures ? 1 : 0;
}
