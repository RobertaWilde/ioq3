/*
===========================================================================

Dependency-ordered entity creation for newly joined clients.

The network stream remains in entity-number order for delta compression.
This helper turns one complete snapshot batch into a creation order in which
every entity reference that is present in the same batch is created first.
References to engine slots (world/none), invalid numbers, self references,
and entities supplied outside the batch are treated as already available.

The header is intentionally dependency-free so the cgame module and the
standalone boundary/stress tests can share the exact same ordering rules.

===========================================================================
*/

#ifndef ENTITY_CREATION_ORDER_H
#define ENTITY_CREATION_ORDER_H

#include "q_shared.h"

#define ENTITY_CREATION_ORDER_MAX_BATCH	256
#define ENTITY_CREATION_ORDER_MAX_REFS	6

typedef enum {
	ENTITY_CREATION_ORDER_OK = 0,
	ENTITY_CREATION_ORDER_INVALID = 1,
	ENTITY_CREATION_ORDER_DUPLICATE = 2,
	ENTITY_CREATION_ORDER_CYCLE = 3,
	ENTITY_CREATION_ORDER_MISSING = 4
} entity_creation_order_status_t;

typedef struct {
	int		number;
	int		references[ENTITY_CREATION_ORDER_MAX_REFS];
	int		referenceCount;
} entity_creation_node_t;

typedef struct {
	int		indices[ENTITY_CREATION_ORDER_MAX_BATCH];
	int		count;
	int		status;
	int		offendingNumber;
	int		missingNumber;
} entity_creation_plan_t;

typedef struct {
	int				generation;
	unsigned char	created[MAX_GENTITIES];
	int				createdCount;
	int				duplicateCount;
} entity_creation_ledger_t;

typedef qboolean ( *entity_creation_callback_t )( void *userData, int entityNumber,
	const entityState_t *state );

static ID_INLINE qboolean EntityCreationOrder_IsNormalNumber( int number ) {
	return number >= 0 && number < ENTITYNUM_WORLD;
}

static ID_INLINE qboolean EntityCreationOrder_AddReference( entity_creation_node_t *node,
	int reference ) {
	int	i;

	if ( node == NULL || !EntityCreationOrder_IsNormalNumber( reference ) ||
		reference == node->number ) {
		return qfalse;
	}

	for ( i = 0; i < node->referenceCount; i++ ) {
		if ( node->references[i] == reference ) {
			return qtrue;
		}
	}

	if ( node->referenceCount >= ENTITY_CREATION_ORDER_MAX_REFS ) {
		return qfalse;
	}

	node->references[node->referenceCount++] = reference;
	return qtrue;
}

/*
Collect the fields that the entity-state encoder marks with GENTITYNUM_BITS.
Game-specific event parameters that sometimes carry an entity number are
covered by the initial snapshot's two-phase copy-then-event ordering.
*/
static ID_INLINE void EntityCreationOrder_CollectStateReferences(
	const entityState_t *state, entity_creation_node_t *node ) {
	if ( state == NULL || node == NULL ) {
		return;
	}

	node->number = state->number;
	node->referenceCount = 0;

	EntityCreationOrder_AddReference( node, state->otherEntityNum );
	EntityCreationOrder_AddReference( node, state->otherEntityNum2 );
	EntityCreationOrder_AddReference( node, state->groundEntityNum );
}

/*
Plan a stable topological order for already-collected nodes.
Ties are resolved by ascending entity number, which keeps the common
numeric-order stream deterministic while still honoring dependencies.
*/
static ID_INLINE entity_creation_order_status_t EntityCreationOrder_PlanNodes(
	const entity_creation_node_t *nodes, int nodeCount, entity_creation_plan_t *plan ) {
	int		numberIndex[MAX_GENTITIES];
	int		indegree[ENTITY_CREATION_ORDER_MAX_BATCH];
	int		head[ENTITY_CREATION_ORDER_MAX_BATCH];
	int		nextEdge[ENTITY_CREATION_ORDER_MAX_BATCH * ENTITY_CREATION_ORDER_MAX_REFS];
	int		edgeTarget[ENTITY_CREATION_ORDER_MAX_BATCH * ENTITY_CREATION_ORDER_MAX_REFS];
	unsigned char emitted[ENTITY_CREATION_ORDER_MAX_BATCH];
	int		heap[ENTITY_CREATION_ORDER_MAX_BATCH];
	int		edgeCount;
	int		heapSize;
	int		emittedCount;
	int		chosen;
	int		i;
	int		referenceIndex;
	int		edgeIndex;
	int		heapPosition;
	int		parent;
	int		leftChild;
	int		rightChild;
	int		smallest;
	int		swapValue;
	int		dependent;

	if ( nodes == NULL || plan == NULL || nodeCount < 0 ||
		nodeCount > ENTITY_CREATION_ORDER_MAX_BATCH ) {
		return ENTITY_CREATION_ORDER_INVALID;
	}

	Com_Memset( plan, 0, sizeof( *plan ) );
	Com_Memset( emitted, 0, sizeof( emitted ) );

	for ( i = 0; i < MAX_GENTITIES; i++ ) {
		numberIndex[i] = -1;
	}
	for ( i = 0; i < nodeCount; i++ ) {
		head[i] = -1;
		indegree[i] = 0;
	}

	for ( i = 0; i < nodeCount; i++ ) {
		if ( !EntityCreationOrder_IsNormalNumber( nodes[i].number ) ) {
			plan->status = ENTITY_CREATION_ORDER_INVALID;
			plan->offendingNumber = nodes[i].number;
			return plan->status;
		}
		if ( numberIndex[nodes[i].number] != -1 ) {
			plan->status = ENTITY_CREATION_ORDER_DUPLICATE;
			plan->offendingNumber = nodes[i].number;
			return plan->status;
		}
		numberIndex[nodes[i].number] = i;
	}

	edgeCount = 0;
	for ( i = 0; i < nodeCount; i++ ) {
		for ( referenceIndex = 0; referenceIndex < nodes[i].referenceCount;
			referenceIndex++ ) {
			int dependencyIndex = numberIndex[nodes[i].references[referenceIndex]];
			if ( dependencyIndex == -1 ) {
				continue;
			}
			edgeTarget[edgeCount] = i;
			nextEdge[edgeCount] = head[dependencyIndex];
			head[dependencyIndex] = edgeCount;
			edgeCount++;
			indegree[i]++;
		}
	}

	emittedCount = 0;
	heapSize = 0;
	for ( i = 0; i < nodeCount; i++ ) {
		if ( indegree[i] != 0 ) {
			continue;
		}
		heap[heapSize] = i;
		heapPosition = heapSize;
		heapSize++;
		while ( heapPosition > 0 ) {
			parent = ( heapPosition - 1 ) / 2;
			if ( nodes[heap[parent]].number <= nodes[heap[heapPosition]].number ) {
				break;
			}
			swapValue = heap[parent];
			heap[parent] = heap[heapPosition];
			heap[heapPosition] = swapValue;
			heapPosition = parent;
		}
	}

	while ( heapSize > 0 ) {
		chosen = heap[0];
		heapSize--;
		if ( heapSize > 0 ) {
			heap[0] = heap[heapSize];
			heapPosition = 0;
			for ( ;; ) {
				leftChild = heapPosition * 2 + 1;
				rightChild = leftChild + 1;
				smallest = heapPosition;
				if ( leftChild < heapSize &&
					nodes[heap[leftChild]].number < nodes[heap[smallest]].number ) {
					smallest = leftChild;
				}
				if ( rightChild < heapSize &&
					nodes[heap[rightChild]].number < nodes[heap[smallest]].number ) {
					smallest = rightChild;
				}
				if ( smallest == heapPosition ) {
					break;
				}
				swapValue = heap[heapPosition];
				heap[heapPosition] = heap[smallest];
				heap[smallest] = swapValue;
				heapPosition = smallest;
			}
		}

		emitted[chosen] = 1;
		plan->indices[emittedCount++] = chosen;
		plan->count = emittedCount;

		for ( edgeIndex = head[chosen]; edgeIndex != -1;
			edgeIndex = nextEdge[edgeIndex] ) {
			dependent = edgeTarget[edgeIndex];
			if ( --indegree[dependent] != 0 ) {
				continue;
			}
			heap[heapSize] = dependent;
			heapPosition = heapSize;
			heapSize++;
			while ( heapPosition > 0 ) {
				parent = ( heapPosition - 1 ) / 2;
				if ( nodes[heap[parent]].number <= nodes[heap[heapPosition]].number ) {
					break;
				}
				swapValue = heap[parent];
				heap[parent] = heap[heapPosition];
				heap[heapPosition] = swapValue;
				heapPosition = parent;
			}
		}
	}

	if ( emittedCount < nodeCount ) {
		plan->count = emittedCount;
		plan->status = ENTITY_CREATION_ORDER_CYCLE;
		plan->offendingNumber = 0;
		for ( i = 0; i < nodeCount; i++ ) {
			if ( !emitted[i] &&
				( plan->offendingNumber == 0 ||
					nodes[i].number < plan->offendingNumber ) ) {
				plan->offendingNumber = nodes[i].number;
			}
		}
		return plan->status;
	}

	plan->status = ENTITY_CREATION_ORDER_OK;
	return plan->status;
}

static ID_INLINE entity_creation_order_status_t EntityCreationOrder_BuildStates(
	const entityState_t *states, int count, entity_creation_plan_t *plan ) {
	entity_creation_node_t nodes[ENTITY_CREATION_ORDER_MAX_BATCH];
	int	i;

	if ( states == NULL || plan == NULL || count < 0 ||
		count > ENTITY_CREATION_ORDER_MAX_BATCH ) {
		return ENTITY_CREATION_ORDER_INVALID;
	}

	for ( i = 0; i < count; i++ ) {
		EntityCreationOrder_CollectStateReferences( &states[i], &nodes[i] );
	}

	return EntityCreationOrder_PlanNodes( nodes, count, plan );
}

/*
Strict completeness check for a room/join manifest.  Unlike planning, a
normal entity reference must identify one of the states in this batch.
Engine world/none slots and out-of-range values are not entity dependencies.
*/
static ID_INLINE entity_creation_order_status_t EntityCreationOrder_ValidateBatchReferences(
	const entityState_t *states, int count, int *missingNumber ) {
	int	present[MAX_GENTITIES];
	entity_creation_node_t node = { 0 };
	int	i;
	int	r;

	if ( states == NULL || count < 0 || count > ENTITY_CREATION_ORDER_MAX_BATCH ) {
		return ENTITY_CREATION_ORDER_INVALID;
	}

	Com_Memset( present, 0, sizeof( present ) );
	for ( i = 0; i < count; i++ ) {
		if ( !EntityCreationOrder_IsNormalNumber( states[i].number ) ) {
			if ( missingNumber != NULL ) {
				*missingNumber = states[i].number;
			}
			return ENTITY_CREATION_ORDER_INVALID;
		}
		present[states[i].number] = 1;
	}

	for ( i = 0; i < count; i++ ) {
		EntityCreationOrder_CollectStateReferences( &states[i], &node );
		for ( r = 0; r < node.referenceCount; r++ ) {
			if ( !present[node.references[r]] ) {
				if ( missingNumber != NULL ) {
					*missingNumber = node.references[r];
				}
				return ENTITY_CREATION_ORDER_MISSING;
			}
		}
	}

	return ENTITY_CREATION_ORDER_OK;
}

static ID_INLINE void EntityCreationLedger_Init( entity_creation_ledger_t *ledger,
	int generation ) {
	if ( ledger == NULL ) {
		return;
	}
	Com_Memset( ledger, 0, sizeof( *ledger ) );
	ledger->generation = generation;
}

/*
Claim one entity for a join generation.  A repeated claim is a duplicate
creation attempt and is counted instead of creating the entity again.
*/
static ID_INLINE qboolean EntityCreationLedger_Claim( entity_creation_ledger_t *ledger,
	int entityNumber ) {
	if ( ledger == NULL || !EntityCreationOrder_IsNormalNumber( entityNumber ) ) {
		return qfalse;
	}
	if ( ledger->created[entityNumber] ) {
		ledger->duplicateCount++;
		return qfalse;
	}
	ledger->created[entityNumber] = 1;
	ledger->createdCount++;
	return qtrue;
}

/*
Apply a batch in dependency order.  The ledger makes retransmitted batches
idempotent; the callback is invoked only for the first claim of each entity.
*/
static ID_INLINE entity_creation_order_status_t EntityCreationOrder_ApplyStates(
	const entityState_t *states, int count, entity_creation_ledger_t *ledger,
	void *userData, entity_creation_callback_t createEntity ) {
	entity_creation_plan_t plan;
	entity_creation_order_status_t status;
	int	orderIndex;
	int	stateIndex;
	int	entityNumber;

	status = EntityCreationOrder_BuildStates( states, count, &plan );
	if ( status != ENTITY_CREATION_ORDER_OK ) {
		return status;
	}

	for ( orderIndex = 0; orderIndex < plan.count; orderIndex++ ) {
		stateIndex = plan.indices[orderIndex];
		entityNumber = states[stateIndex].number;

		if ( !EntityCreationLedger_Claim( ledger, entityNumber ) ) {
			continue;
		}
		if ( createEntity != NULL &&
			!createEntity( userData, entityNumber, &states[stateIndex] ) ) {
			return ENTITY_CREATION_ORDER_INVALID;
		}
	}

	return ENTITY_CREATION_ORDER_OK;
}

#endif
