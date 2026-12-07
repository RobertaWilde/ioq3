/*
===========================================================================
Seat reservation core: seat -> occupant -> reservation expiry -> state.

This file is intentionally free of any Quake dependencies so the decision
logic can be unit tested and benchmarked standalone (see
code/tests/test_sv_seat.c). Only standard C is used here.
===========================================================================
*/
#ifndef SV_SEAT_CORE_H
#define SV_SEAT_CORE_H

/* maximum length of an occupant identity string ("g:<guid>" or "ip:<addr>") */
#define SV_SEAT_ID_LEN 64

typedef enum {
	SV_SEAT_FREE = 0,	/* seat can be handed out */
	SV_SEAT_OCCUPIED,	/* seat has an online occupant */
	SV_SEAT_RESERVED,	/* occupant disconnected, seat kept until reserveExpiry */
	SV_SEAT_CLOSED		/* seat closed by the room owner */
} svSeatState_t;

typedef struct {
	svSeatState_t	state;
	char			occupant[SV_SEAT_ID_LEN];	/* identity of the (last) occupant */
	int				reserveExpiry;				/* reservation expires at this time (ms) */
	int				disconnectTime;				/* when the occupant disconnected (ms) */
} svSeat_t;

typedef struct {
	svSeat_t	*seats;
	int			numSeats;
	int			freeCount;		/* number of SV_SEAT_FREE seats */
	int			reservedCount;	/* number of SV_SEAT_RESERVED seats */
	int			*hashSlots;		/* open addressing: occupant id -> seat + 1 */
	int			hashSize;		/* power of two */
} svSeatTable_t;

/* decide() return values below zero */
#define SV_SEAT_DECIDE_FULL			(-1)	/* no usable seat (reserved seats of others are protected) */
#define SV_SEAT_DECIDE_DUPLICATE	(-2)	/* same account already online on another seat */

#ifdef __cplusplus
extern "C" {
#endif

int		SV_SeatTableInit( svSeatTable_t *table, int numSeats );
void	SV_SeatTableFree( svSeatTable_t *table );
int		SV_SeatTableResize( svSeatTable_t *table, int numSeats );

/*
 * Entry decision. Pure query besides lazy expiry of reservations whose
 * deadline has passed (a reservation is valid while now < reserveExpiry,
 * so "now == reserveExpiry" means the seat is released).
 *
 * Returns a seat number >= 0, SV_SEAT_DECIDE_FULL, or
 * SV_SEAT_DECIDE_DUPLICATE (only when checkDuplicate is non-zero and the
 * identity already occupies a seat; *conflictSeat then holds that seat).
 */
int		SV_SeatTableDecide( svSeatTable_t *table, const char *id, int startIndex,
							int now, int checkDuplicate, int *conflictSeat );

void	SV_SeatTableOccupy( svSeatTable_t *table, int seat, const char *id );
void	SV_SeatTableReserve( svSeatTable_t *table, int seat, int now, int reserveMs );
void	SV_SeatTableRelease( svSeatTable_t *table, int seat );

/* close returns the state the seat had before it was closed */
svSeatState_t	SV_SeatTableClose( svSeatTable_t *table, int seat );
void	SV_SeatTableOpen( svSeatTable_t *table, int seat );

/* expire all reservations with reserveExpiry <= now, returns expirations */
int		SV_SeatTableSweep( svSeatTable_t *table, int now );

/* hash lookup: seat number for identity or -1 (SV_SEAT_OCCUPIED/SV_SEAT_RESERVED only) */
int		SV_SeatTableFind( const svSeatTable_t *table, const char *id );

#ifdef __cplusplus
}
#endif

#endif /* SV_SEAT_CORE_H */
