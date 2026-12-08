/*
===========================================================================

Spectator free-camera visibility policy and cheap PVS helpers.

The server remains authoritative: SV_BuildClientSnapshot uses these helpers
while deciding which entity states may be written to a client snapshot.
The helpers are intentionally header-only so the same boundary and cluster
rules can be exercised by the standalone visibility tests without linking
the complete server.

===========================================================================
*/

#ifndef SV_SPECTATOR_VISIBILITY_H
#define SV_SPECTATOR_VISIBILITY_H

#include "../qcommon/q_shared.h"

/*
World model bounds are expanded by one unit while loading.  Keep the policy
strict at the compiled world boundary instead of adding a large camera
margin that would still expose entities from outside the arena.
*/
#define SV_SPECTATOR_VIS_BOUND_EPSILON	0.0f

static ID_INLINE qboolean SV_SpectatorVisibility_PointInBounds(
	const vec3_t point, const vec3_t mins, const vec3_t maxs, float epsilon ) {
	int	axis;

	for ( axis = 0; axis < 3; axis++ ) {
		if ( point[axis] < mins[axis] - epsilon ||
		     point[axis] > maxs[axis] + epsilon ) {
			return qfalse;
		}
	}

	return qtrue;
}

static ID_INLINE qboolean SV_SpectatorVisibility_ClusterInPVS(
	const byte *pvs, int pvsBytes, int cluster ) {
	if ( pvs == NULL || pvsBytes <= 0 || cluster < 0 ||
	     cluster >= pvsBytes * 8 ) {
		return qfalse;
	}

	return ( pvs[cluster >> 3] & ( 1 << ( cluster & 7 ) ) ) ? qtrue : qfalse;
}

/*
Matches the historical SV_AddEntitiesVisibleFromPoint() cluster test,
including the compacted first MAX_ENT_CLUSTERS list and the numeric overflow
range stored in lastCluster.  Callers provide engine-validated PVS storage
and cluster ids, so the hot loop keeps the same memory access pattern.
*/
static ID_INLINE qboolean SV_SpectatorVisibility_EntityClustersVisible(
	int numClusters, const int *clusters, int lastCluster,
	const byte *pvs ) {
	int	i;
	int	cluster;

	if ( numClusters <= 0 || clusters == NULL ) {
		return qfalse;
	}

	for ( i = 0; i < numClusters; i++ ) {
		cluster = clusters[i];
		if ( pvs[cluster >> 3] & ( 1 << ( cluster & 7 ) ) ) {
			return qtrue;
		}
	}

	if ( lastCluster != 0 ) {
		cluster = clusters[numClusters - 1];
		for ( ; cluster <= lastCluster; cluster++ ) {
			if ( pvs[cluster >> 3] & ( 1 << ( cluster & 7 ) ) ) {
				return qtrue;
			}
		}
	}

	return qfalse;
}

#endif
