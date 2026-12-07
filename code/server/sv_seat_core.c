/*
===========================================================================
Seat reservation core, see sv_seat_core.h. Pure C, no Quake dependencies.

Complexity: identity lookup is O(1) amortized through an open addressing
hash table; picking a free seat is an O(n) scan of integer state compares
(a few microseconds for 1000 seats, far below the 0.5 ms budget).
===========================================================================
*/
#include "sv_seat_core.h"

#include <stdlib.h>
#include <string.h>

#define SV_SEAT_HASH_EMPTY		0
#define SV_SEAT_HASH_TOMBSTONE	(-1)

static unsigned int SV_SeatHashId( const char *id ) {
	unsigned int hash = 2166136261u;

	while ( *id ) {
		hash ^= (unsigned char)*id++;
		hash *= 16777619u;
	}
	return hash ? hash : 1u;
}

static int SV_SeatHashFindSlot( const svSeatTable_t *table, const char *id ) {
	unsigned int mask = (unsigned int)table->hashSize - 1u;
	unsigned int pos = SV_SeatHashId( id ) & mask;
	int firstTombstone = -1;

	for (;;) {
		int slot = table->hashSlots[pos];

		if ( slot == SV_SEAT_HASH_EMPTY ) {
			return firstTombstone >= 0 ? firstTombstone : (int)pos;
		}
		if ( slot == SV_SEAT_HASH_TOMBSTONE ) {
			if ( firstTombstone < 0 ) {
				firstTombstone = (int)pos;
			}
		} else if ( !strcmp( table->seats[slot - 1].occupant, id ) ) {
			return (int)pos;
		}
		pos = ( pos + 1u ) & mask;
	}
}

int SV_SeatTableFind( const svSeatTable_t *table, const char *id ) {
	int slot;

	if ( !table->hashSlots || !id || !id[0] ) {
		return -1;
	}
	slot = SV_SeatHashFindSlot( table, id );
	if ( table->hashSlots[slot] > 0 ) {
		return table->hashSlots[slot] - 1;
	}
	return -1;
}

/* insert only if the identity is not present yet */
static void SV_SeatHashInsert( svSeatTable_t *table, const char *id, int seat ) {
	int slot;

	if ( !id || !id[0] ) {
		return;
	}
	slot = SV_SeatHashFindSlot( table, id );
	if ( table->hashSlots[slot] <= 0 ) {
		table->hashSlots[slot] = seat + 1;
	}
}

/* remove only if the hash entry currently points at this seat */
static void SV_SeatHashRemove( svSeatTable_t *table, const char *id, int seat ) {
	int slot;

	if ( !table->hashSlots || !id || !id[0] ) {
		return;
	}
	slot = SV_SeatHashFindSlot( table, id );
	if ( table->hashSlots[slot] == seat + 1 ) {
		table->hashSlots[slot] = SV_SEAT_HASH_TOMBSTONE;
	}
}

static int SV_SeatHashSizeFor( int numSeats ) {
	int size = 16;

	while ( size < numSeats * 2 ) {
		size <<= 1;
	}
	return size;
}

int SV_SeatTableInit( svSeatTable_t *table, int numSeats ) {
	memset( table, 0, sizeof( *table ) );
	if ( numSeats <= 0 ) {
		return 0;
	}
	table->seats = (svSeat_t *)calloc( (size_t)numSeats, sizeof( svSeat_t ) );
	table->hashSize = SV_SeatHashSizeFor( numSeats );
	table->hashSlots = (int *)calloc( (size_t)table->hashSize, sizeof( int ) );
	if ( !table->seats || !table->hashSlots ) {
		SV_SeatTableFree( table );
		return 0;
	}
	table->numSeats = numSeats;
	table->freeCount = numSeats;
	return 1;
}

void SV_SeatTableFree( svSeatTable_t *table ) {
	free( table->seats );
	free( table->hashSlots );
	memset( table, 0, sizeof( *table ) );
}

int SV_SeatTableResize( svSeatTable_t *table, int numSeats ) {
	svSeatTable_t resized;
	int i, keep;

	if ( SV_SeatTableInit( &resized, numSeats ) != 1 ) {
		return 0;
	}
	keep = numSeats < table->numSeats ? numSeats : table->numSeats;
	resized.freeCount = numSeats - keep;	/* seats added by the resize */
	for ( i = 0; i < keep; i++ ) {
		resized.seats[i] = table->seats[i];
		switch ( resized.seats[i].state ) {
		case SV_SEAT_FREE:
			resized.freeCount++;
			break;
		case SV_SEAT_RESERVED:
			resized.reservedCount++;
			/* fall through */
		case SV_SEAT_OCCUPIED:
			SV_SeatHashInsert( &resized, resized.seats[i].occupant, i );
			break;
		default:
			break;
		}
	}
	SV_SeatTableFree( table );
	*table = resized;
	return 1;
}

void SV_SeatTableOccupy( svSeatTable_t *table, int seat, const char *id ) {
	svSeat_t *s;

	if ( seat < 0 || seat >= table->numSeats ) {
		return;
	}
	s = &table->seats[seat];
	if ( s->state == SV_SEAT_FREE ) {
		table->freeCount--;
	} else if ( s->state == SV_SEAT_RESERVED ) {
		table->reservedCount--;
	}
	s->state = SV_SEAT_OCCUPIED;
	s->reserveExpiry = 0;
	s->disconnectTime = 0;
	if ( id ) {
		strncpy( s->occupant, id, sizeof( s->occupant ) - 1 );
		s->occupant[sizeof( s->occupant ) - 1] = '\0';
	}
	SV_SeatHashInsert( table, s->occupant, seat );
}

void SV_SeatTableReserve( svSeatTable_t *table, int seat, int now, int reserveMs ) {
	svSeat_t *s;

	if ( seat < 0 || seat >= table->numSeats ) {
		return;
	}
	s = &table->seats[seat];
	if ( s->state != SV_SEAT_OCCUPIED || reserveMs <= 0 || !s->occupant[0] ) {
		SV_SeatTableRelease( table, seat );
		return;
	}
	s->state = SV_SEAT_RESERVED;
	s->disconnectTime = now;
	s->reserveExpiry = now + reserveMs;
	table->reservedCount++;
}

void SV_SeatTableRelease( svSeatTable_t *table, int seat ) {
	svSeat_t *s;

	if ( seat < 0 || seat >= table->numSeats ) {
		return;
	}
	s = &table->seats[seat];
	if ( s->state == SV_SEAT_FREE ) {
		return;
	}
	if ( s->state == SV_SEAT_RESERVED ) {
		table->reservedCount--;
	}
	SV_SeatHashRemove( table, s->occupant, seat );
	s->state = SV_SEAT_FREE;
	s->occupant[0] = '\0';
	s->reserveExpiry = 0;
	s->disconnectTime = 0;
	table->freeCount++;
}

svSeatState_t SV_SeatTableClose( svSeatTable_t *table, int seat ) {
	svSeat_t *s;
	svSeatState_t previous;

	if ( seat < 0 || seat >= table->numSeats ) {
		return SV_SEAT_CLOSED;
	}
	s = &table->seats[seat];
	previous = s->state;
	if ( previous == SV_SEAT_FREE ) {
		table->freeCount--;
	} else if ( previous == SV_SEAT_RESERVED ) {
		table->reservedCount--;
	}
	SV_SeatHashRemove( table, s->occupant, seat );
	s->state = SV_SEAT_CLOSED;
	s->occupant[0] = '\0';
	s->reserveExpiry = 0;
	s->disconnectTime = 0;
	return previous;
}

void SV_SeatTableOpen( svSeatTable_t *table, int seat ) {
	svSeat_t *s;

	if ( seat < 0 || seat >= table->numSeats ) {
		return;
	}
	s = &table->seats[seat];
	if ( s->state != SV_SEAT_CLOSED ) {
		return;
	}
	s->state = SV_SEAT_FREE;
	table->freeCount++;
}

int SV_SeatTableSweep( svSeatTable_t *table, int now ) {
	int i, expired = 0;

	for ( i = 0; i < table->numSeats; i++ ) {
		svSeat_t *s = &table->seats[i];

		if ( s->state == SV_SEAT_RESERVED && now >= s->reserveExpiry ) {
			SV_SeatTableRelease( table, i );
			expired++;
		}
	}
	return expired;
}

static int SV_SeatTableFirstFree( const svSeatTable_t *table, int startIndex ) {
	int i;

	for ( i = startIndex; i < table->numSeats; i++ ) {
		if ( table->seats[i].state == SV_SEAT_FREE ) {
			return i;
		}
	}
	return -1;
}

int SV_SeatTableDecide( svSeatTable_t *table, const char *id, int startIndex,
						int now, int checkDuplicate, int *conflictSeat ) {
	int seat;

	if ( conflictSeat ) {
		*conflictSeat = -1;
	}
	if ( startIndex < 0 ) {
		startIndex = 0;
	}

	/* identity lookup: reconnects get their original seat back with
	 * priority, even when every other seat is taken */
	if ( id && id[0] ) {
		seat = SV_SeatTableFind( table, id );
		if ( seat >= 0 ) {
			const svSeat_t *s = &table->seats[seat];

			if ( s->state == SV_SEAT_RESERVED ) {
				if ( now < s->reserveExpiry ) {
					return seat;
				}
				/* reservation just expired: release and fall through */
				SV_SeatTableRelease( table, seat );
			} else if ( s->state == SV_SEAT_OCCUPIED ) {
				if ( checkDuplicate ) {
					if ( conflictSeat ) {
						*conflictSeat = seat;
					}
					return SV_SEAT_DECIDE_DUPLICATE;
				}
				/* shared identity (e.g. same IP, no guid): not treated
				 * as the same account, find a fresh seat instead */
			}
		}
	}

	seat = SV_SeatTableFirstFree( table, startIndex );
	if ( seat < 0 && table->reservedCount > 0 ) {
		/* expire reservations lazily before concluding the room is full */
		SV_SeatTableSweep( table, now );
		seat = SV_SeatTableFirstFree( table, startIndex );
	}
	if ( seat >= 0 ) {
		return seat;
	}

	return SV_SEAT_DECIDE_FULL;
}
