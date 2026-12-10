/*
===========================================================================

Idempotent user command tracking.

Every usercmd_t carries a stable, client-generated commandId.  The server
keeps one of these windows per client so that a command which is delivered
more than once (packet duplication, cl_packetdup retransmits, or a client
reconnecting and replaying its unacknowledged commands) takes effect a
single time.

The window records every commandId already applied in a fixed-width bitmap
and keeps the result of the most recent commands so a duplicate can be
replayed byte-for-byte instead of being executed again.  Commands must
arrive in non-decreasing commandId order: a late duplicate of a command
that has already been applied is identified as such and never re-enters
the game logic, so it cannot disturb commands that already took effect.

===========================================================================
*/

#ifndef __Q_IDEMPOTENT_H__
#define __Q_IDEMPOTENT_H__

#include "../qcommon/q_shared.h"

// Width of the seen-bitmap, in bits.  A command whose commandId is more
// than IDM_WINDOW_BITS behind the high-water mark has aged out and must be
// treated as stale rather than re-executed.
#define IDM_WINDOW_BITS		256
#define IDM_WINDOW_BYTES	(IDM_WINDOW_BITS / 8)
#define IDM_WINDOW_MASK		(IDM_WINDOW_BITS - 1)

// Number of command results retained for exact replay of duplicates.
#define IDM_RESULT_SLOTS	64
#define IDM_RESULT_MASK		(IDM_RESULT_SLOTS - 1)

// Opaque outcome recorded when a command is first applied, used to answer a
// replay with exactly the same answer instead of executing the command a
// second time.  The contents are defined by the caller; the idempotency
// layer only stores/copies them.
#ifndef IDM_RESULT_DEFINED
typedef struct idmResult_s {
	int		commandTime;	// serverTime of the applied usercmd_t
	int		applied;		// nonzero: the command produced its effect
} idmResult_t;
#define IDM_RESULT_DEFINED
#endif

typedef enum {
	IDM_FIRST,		// never seen before, caller must apply the command
	IDM_DUPLICATE,	// already applied, caller must replay storedResult
	IDM_STALE		// too old to identify, caller must discard it
} idmVerdict_t;

typedef struct idempotentWindow_s {
	unsigned int	highId;								// highest commandId observed
	unsigned int	seen[IDM_WINDOW_BYTES / sizeof(unsigned int)];
	int				haveHigh;							// highId is valid
	int				windowBase;							// commandId == highId maps here
	int				resultId[IDM_RESULT_SLOTS];			// commandId per slot, 0 = empty
	idmResult_t		result[IDM_RESULT_SLOTS];
} idempotentWindow_t;

// Reset all tracking state (e.g. when a client slot is freed).
void IDM_Clear( idempotentWindow_t *window );

// Classify a command without mutating the window.
idmVerdict_t IDM_Classify( const idempotentWindow_t *window, unsigned int commandId );

// Record that a new command has been applied together with its result.
void IDM_Record( idempotentWindow_t *window, unsigned int commandId, const idmResult_t *result );

// Fetch the result stored for a previously applied command.
// Returns qfalse if the result has aged out.
qboolean IDM_LookupResult( const idempotentWindow_t *window, unsigned int commandId, idmResult_t *out );

#endif // __Q_IDEMPOTENT_H__
