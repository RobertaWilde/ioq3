/*
===========================================================================
Seat reservation: glue between the seat table core (sv_seat_core.c) and
the ioq3 server. Seats map 1:1 to client slots.

Behavior:
 - when a human client disconnects, their seat is kept reserved for
   sv_seatReserveTime milliseconds (counted from the disconnect)
 - a reconnecting client with the same identity (cl_guid, else IP) gets
   their original seat back with priority, even if the room is full
 - once the reservation expires the seat is released for anyone
 - the room owner can close/open seats with seatclose/seatopen
 - a second login with the same account either replaces the old
   connection (sv_seatLoginConflict 1, default) or is rejected (0)
===========================================================================
*/
#include "server.h"

cvar_t	*sv_seatReserveTime;	// ms a seat is kept after a disconnect
cvar_t	*sv_seatLoginConflict;	// 1 = new login replaces old one, 0 = reject new login

/*
==================
SV_SeatInitCvars
==================
*/
void SV_SeatInitCvars( void ) {
	sv_seatReserveTime = Cvar_Get( "sv_seatReserveTime", "120000", 0 );
	Cvar_CheckRange( sv_seatReserveTime, 0, 3600000, qtrue );
	sv_seatLoginConflict = Cvar_Get( "sv_seatLoginConflict", "1", CVAR_ARCHIVE );
	Cvar_CheckRange( sv_seatLoginConflict, 0, 1, qtrue );
}

/*
==================
SV_SeatInit
==================
*/
void SV_SeatInit( void ) {
	if ( SV_SeatTableInit( &svs.seatTable, sv_maxclients->integer ) != 1 ) {
		Com_Error( ERR_FATAL, "SV_SeatInit: out of memory" );
	}
}

/*
==================
SV_SeatShutdown
==================
*/
void SV_SeatShutdown( void ) {
	SV_SeatTableFree( &svs.seatTable );
}

/*
==================
SV_SeatResize
==================
*/
void SV_SeatResize( void ) {
	if ( !svs.seatTable.seats ) {
		return;
	}
	if ( svs.seatTable.numSeats != sv_maxclients->integer ) {
		SV_SeatTableResize( &svs.seatTable, sv_maxclients->integer );
	}
}

/*
==================
SV_SeatIdentity

Identity used to recognize a returning occupant. cl_guid identifies an
account; without it we fall back to the IP address, which is not unique
per account, so callers must not treat it as proof of a duplicate login.
==================
*/
void SV_SeatIdentity( const char *userinfo, char *out, int outSize, qboolean *isAccount ) {
	const char *guid = Info_ValueForKey( userinfo, "cl_guid" );

	if ( guid[0] ) {
		Com_sprintf( out, outSize, "g:%s", guid );
		*isAccount = qtrue;
	} else {
		Com_sprintf( out, outSize, "ip:%s", Info_ValueForKey( userinfo, "ip" ) );
		*isAccount = qfalse;
	}
}

/*
==================
SV_SeatSyncClients

Keep the seat table in sync with the client slots. Bots and any client
that bypassed the seat decision occupy their seat here; slots that were
recycled without a seat transition are released.
==================
*/
static void SV_SeatSyncClients( void ) {
	int		i;
	int		limit = svs.seatTable.numSeats;

	if ( limit > sv_maxclients->integer ) {
		limit = sv_maxclients->integer;
	}
	for ( i = 0; i < limit; i++ ) {
		client_t	*cl = &svs.clients[i];
		svSeat_t	*seat = &svs.seatTable.seats[i];

		if ( cl->state >= CS_CONNECTED && seat->state == SV_SEAT_FREE ) {
			SV_SeatTableOccupy( &svs.seatTable, i, "" );
		} else if ( cl->state == CS_FREE && seat->state == SV_SEAT_OCCUPIED ) {
			SV_SeatTableRelease( &svs.seatTable, i );
		}
	}
}

/*
==================
SV_SeatDecideForConnect

Entry decision for a new connection. Returns a seat number >= 0,
SV_SEAT_DECIDE_FULL or SV_SEAT_DECIDE_DUPLICATE (account already online,
*conflictSeat receives the seat of the existing connection).
==================
*/
int SV_SeatDecideForConnect( const char *id, qboolean isAccount, int startIndex, int *conflictSeat ) {
	int i;

	if ( conflictSeat ) {
		*conflictSeat = -1;
	}
	if ( !svs.seatTable.seats ) {
		// seat table not up yet: fall back to the classic first free slot
		for ( i = startIndex; i < sv_maxclients->integer; i++ ) {
			if ( svs.clients[i].state == CS_FREE ) {
				return i;
			}
		}
		return SV_SEAT_DECIDE_FULL;
	}
	SV_SeatSyncClients();
	return SV_SeatTableDecide( &svs.seatTable, id, startIndex, svs.time,
							   isAccount, conflictSeat );
}

/*
==================
SV_SeatDecideBot
==================
*/
int SV_SeatDecideBot( void ) {
	int i;

	if ( !svs.seatTable.seats ) {
		for ( i = 0; i < sv_maxclients->integer; i++ ) {
			if ( svs.clients[i].state == CS_FREE ) {
				return i;
			}
		}
		return -1;
	}
	SV_SeatSyncClients();
	for ( i = 0; i < svs.seatTable.numSeats; i++ ) {
		if ( svs.seatTable.seats[i].state == SV_SEAT_FREE ) {
			return i;
		}
	}
	return -1;
}

/*
==================
SV_SeatOnConnect
==================
*/
void SV_SeatOnConnect( int clientNum, const char *id ) {
	if ( !svs.seatTable.seats ) {
		return;
	}
	SV_SeatTableOccupy( &svs.seatTable, clientNum, id );
}

/*
==================
SV_SeatOnDisconnect
==================
*/
void SV_SeatOnDisconnect( int clientNum, qboolean isBot ) {
	if ( !svs.seatTable.seats ) {
		return;
	}
	if ( isBot ) {
		// bots never come back, no reason to hold their seat
		SV_SeatTableRelease( &svs.seatTable, clientNum );
	} else {
		SV_SeatTableReserve( &svs.seatTable, clientNum, svs.time,
							 sv_seatReserveTime->integer );
	}
}

/*
==================
SV_SeatIsClosed
==================
*/
qboolean SV_SeatIsClosed( int clientNum ) {
	if ( !svs.seatTable.seats || clientNum < 0 || clientNum >= svs.seatTable.numSeats ) {
		return qfalse;
	}
	return svs.seatTable.seats[clientNum].state == SV_SEAT_CLOSED;
}

/*
==================
SV_SeatStatus_f
==================
*/
void SV_SeatStatus_f( void ) {
	int			i;
	const char	*stateNames[] = { "free", "occupied", "reserved", "closed" };

	if ( !svs.seatTable.seats ) {
		Com_Printf( "Seat table not initialized.\n" );
		return;
	}
	SV_SeatSyncClients();
	Com_Printf( "seat state    occupant                          reserve\n" );
	Com_Printf( "---- -------- --------------------------------- -------\n" );
	for ( i = 0; i < svs.seatTable.numSeats; i++ ) {
		svSeat_t *seat = &svs.seatTable.seats[i];

		if ( seat->state == SV_SEAT_RESERVED ) {
			int remaining = seat->reserveExpiry - svs.time;

			if ( remaining < 0 ) {
				remaining = 0;
			}
			Com_Printf( "%4i %-8s %-33s %i ms\n", i, stateNames[seat->state],
						seat->occupant, remaining );
		} else {
			Com_Printf( "%4i %-8s %-33s -\n", i, stateNames[seat->state],
						seat->occupant[0] ? seat->occupant : "-" );
		}
	}
	Com_Printf( "%i seats, %i free, %i reserved\n", svs.seatTable.numSeats,
				svs.seatTable.freeCount, svs.seatTable.reservedCount );
}

/*
==================
SV_SeatClose_f
==================
*/
void SV_SeatClose_f( void ) {
	int				seatNum;
	svSeatState_t	previous;

	if ( !svs.seatTable.seats ) {
		Com_Printf( "Seat table not initialized.\n" );
		return;
	}
	if ( Cmd_Argc() != 2 ) {
		Com_Printf( "Usage: seatclose <seat number>\n" );
		return;
	}
	seatNum = atoi( Cmd_Argv( 1 ) );
	if ( seatNum < 0 || seatNum >= svs.seatTable.numSeats ) {
		Com_Printf( "Bad seat number %i.\n", seatNum );
		return;
	}

	SV_SeatSyncClients();
	previous = svs.seatTable.seats[seatNum].state;
	if ( previous == SV_SEAT_CLOSED ) {
		Com_Printf( "Seat %i is already closed.\n", seatNum );
		return;
	}
	if ( previous == SV_SEAT_OCCUPIED && svs.clients[seatNum].state >= CS_CONNECTED ) {
		// dropping first turns the seat reserved, the close below then
		// removes the reservation so the seat stays closed
		SV_DropClient( &svs.clients[seatNum], "seat closed by server" );
	}
	SV_SeatTableClose( &svs.seatTable, seatNum );
	Com_Printf( "Seat %i closed.\n", seatNum );
}

/*
==================
SV_SeatOpen_f
==================
*/
void SV_SeatOpen_f( void ) {
	int seatNum;

	if ( !svs.seatTable.seats ) {
		Com_Printf( "Seat table not initialized.\n" );
		return;
	}
	if ( Cmd_Argc() != 2 ) {
		Com_Printf( "Usage: seatopen <seat number>\n" );
		return;
	}
	seatNum = atoi( Cmd_Argv( 1 ) );
	if ( seatNum < 0 || seatNum >= svs.seatTable.numSeats ) {
		Com_Printf( "Bad seat number %i.\n", seatNum );
		return;
	}
	if ( svs.seatTable.seats[seatNum].state != SV_SEAT_CLOSED ) {
		Com_Printf( "Seat %i is not closed.\n", seatNum );
		return;
	}
	SV_SeatTableOpen( &svs.seatTable, seatNum );
	Com_Printf( "Seat %i opened.\n", seatNum );
}
