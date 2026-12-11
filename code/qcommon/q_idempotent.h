/*
===========================================================================

Idempotent user-command tracking.

Every usercmd_t carries a stable, client-generated commandId.  A command
that is delivered more than once (packet duplication, cl_packetdup
retransmits, or a client reconnecting and replaying unacknowledged
commands) is therefore identified by identity rather than by wall-clock
serverTime.

The window keeps a high-water mark plus a 256-bit sliding bitmap.  A
command inside the window which has already been applied is a duplicate;
one which has aged out is stale and must be discarded instead of executed
again.  Results are retained for callers that want to answer a duplicate
with exactly the same outcome.

===========================================================================
*/

#ifndef __Q_IDEMPOTENT_H__
#define __Q_IDEMPOTENT_H__

#include "q_shared.h"

#define IDM_WINDOW_BITS			256
#define IDM_WINDOW_BYTES		( IDM_WINDOW_BITS / 8 )
#define IDM_WINDOW_MASK			( IDM_WINDOW_BITS - 1 )

#define IDM_RESULT_SLOTS		64
#define IDM_RESULT_MASK			( IDM_RESULT_SLOTS - 1 )

#ifndef IDM_RESULT_DEFINED
typedef struct idmResult_s {
	int		commandTime;	// serverTime of the applied usercmd_t
	int		applied;		// nonzero: the command produced its effect
} idmResult_t;
#define IDM_RESULT_DEFINED
#endif

typedef enum {
	IDM_FIRST,		// never seen, caller may apply it
	IDM_DUPLICATE,	// already applied, caller must not apply it again
	IDM_STALE		// too old to identify, caller must discard it
} idmVerdict_t;

typedef struct idempotentWindow_s {
	unsigned int	highId;							// highest commandId observed
	unsigned int	seen[IDM_WINDOW_BYTES / sizeof(unsigned int)];
	int				haveHigh;						// highId is valid
	int				windowBase;						// bitmap slot for highId
	unsigned int	resultId[IDM_RESULT_SLOTS];		// commandId per slot
	idmResult_t		result[IDM_RESULT_SLOTS];
} idempotentWindow_t;

void IDM_Clear( idempotentWindow_t *window );
idmVerdict_t IDM_Classify( const idempotentWindow_t *window, unsigned int commandId );
void IDM_Record( idempotentWindow_t *window, unsigned int commandId, const idmResult_t *result );
qboolean IDM_LookupResult( const idempotentWindow_t *window, unsigned int commandId, idmResult_t *out );

#endif // __Q_IDEMPOTENT_H__
