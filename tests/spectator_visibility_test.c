#define _POSIX_C_SOURCE 200809L

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "server/sv_spectator_visibility.h"

#define TEST_VIEWER_COUNT		100
#define TEST_ENTITY_COUNT		1024
#define TEST_PVS_BYTES			32
#define TEST_MAX_CLUSTERS		16
#define TEST_BENCH_SAMPLES		240

#define TEST_FLAG_NOCLIENT			0x00000001u
#define TEST_FLAG_CLIENTMASK		0x00000002u
#define TEST_FLAG_BROADCAST			0x00000020u
#define TEST_FLAG_SINGLECLIENT		0x00000100u
#define TEST_FLAG_NOTSINGLECLIENT	0x00000800u

#define CHECK( condition ) do { \
	if ( !( condition ) ) { \
		fprintf( stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition ); \
		return 1; \
	} \
} while ( 0 )

typedef struct {
	int		number;
	int		linked;
	unsigned int	flags;
	int		singleClient;
	int		areaFlood1;
	int		areaFlood2;
	int		numClusters;
	int		clusters[TEST_MAX_CLUSTERS];
	int		lastCluster;
} TestEntity;

typedef struct {
	float	origin[3];
	float	boundsMins[3];
	float	boundsMaxs[3];
	int		freeView;
	int		outsideView;
	int		clientNum;
	int		areaFlood;
	int		cluster;
	byte	pvs[TEST_PVS_BYTES];
} TestViewer;

static TestEntity testEntities[TEST_ENTITY_COUNT];
static TestViewer insideViewers[TEST_VIEWER_COUNT];
static TestViewer outsideViewers[TEST_VIEWER_COUNT];
static int legacyOutput[TEST_VIEWER_COUNT][TEST_ENTITY_COUNT];
static int newOutput[TEST_VIEWER_COUNT][TEST_ENTITY_COUNT];
static int legacyCounts[TEST_VIEWER_COUNT];
static int newCounts[TEST_VIEWER_COUNT];
static unsigned int testRandomState;

static unsigned int TestRandom( void ) {
	testRandomState = testRandomState * 1664525u + 1013904223u;
	return testRandomState;
}

static double TestNowMs( void ) {
	struct timespec timestamp;

	clock_gettime( CLOCK_MONOTONIC, &timestamp );
	return (double)timestamp.tv_sec * 1000.0 +
		(double)timestamp.tv_nsec / 1000000.0;
}

static int TestDoubleCompare( const void *left, const void *right ) {
	double leftValue = *(const double *)left;
	double rightValue = *(const double *)right;

	if ( leftValue < rightValue ) {
		return -1;
	}
	if ( leftValue > rightValue ) {
		return 1;
	}
	return 0;
}

static double TestMedianMs( double *samples, int count ) {
	qsort( samples, count, sizeof( samples[0] ), TestDoubleCompare );
	return samples[count / 2];
}

static int TestAreasConnected( int viewerFlood, int entityFlood ) {
	return viewerFlood >= 0 && entityFlood >= 0 && viewerFlood == entityFlood;
}

static int TestLegacyEntityVisible( const TestViewer *viewer, const TestEntity *entity ) {
	int clusterIndex;
	int cluster;

	if ( !entity->linked || ( entity->flags & TEST_FLAG_NOCLIENT ) ) {
		return 0;
	}

	if ( entity->flags & TEST_FLAG_SINGLECLIENT ) {
		if ( entity->singleClient != viewer->clientNum ) {
			return 0;
		}
	}

	if ( entity->flags & TEST_FLAG_NOTSINGLECLIENT ) {
		if ( entity->singleClient == viewer->clientNum ) {
			return 0;
		}
	}

	if ( entity->flags & TEST_FLAG_CLIENTMASK ) {
		if ( viewer->clientNum >= 32 ||
		     ( ~entity->singleClient & ( 1 << viewer->clientNum ) ) ) {
			return 0;
		}
	}

	if ( entity->flags & TEST_FLAG_BROADCAST ) {
		return 1;
	}

	if ( !TestAreasConnected( viewer->areaFlood, entity->areaFlood1 ) &&
	     !TestAreasConnected( viewer->areaFlood, entity->areaFlood2 ) ) {
		return 0;
	}

	if ( entity->numClusters == 0 ) {
		return 0;
	}

	for ( clusterIndex = 0; clusterIndex < entity->numClusters; clusterIndex++ ) {
		cluster = entity->clusters[clusterIndex];
		if ( viewer->pvs[cluster >> 3] & ( 1 << ( cluster & 7 ) ) ) {
			return 1;
		}
	}

	if ( entity->lastCluster ) {
		cluster = entity->clusters[entity->numClusters - 1];
		for ( ; cluster <= entity->lastCluster; cluster++ ) {
			if ( viewer->pvs[cluster >> 3] & ( 1 << ( cluster & 7 ) ) ) {
				return 1;
			}
		}
	}

	return 0;
}

static int TestNewEntityVisible( const TestViewer *viewer, const TestEntity *entity ) {
	if ( !entity->linked || ( entity->flags & TEST_FLAG_NOCLIENT ) ) {
		return 0;
	}

	if ( entity->flags & TEST_FLAG_SINGLECLIENT ) {
		if ( entity->singleClient != viewer->clientNum ) {
			return 0;
		}
	}

	if ( entity->flags & TEST_FLAG_NOTSINGLECLIENT ) {
		if ( entity->singleClient == viewer->clientNum ) {
			return 0;
		}
	}

	if ( entity->flags & TEST_FLAG_CLIENTMASK ) {
		if ( viewer->clientNum >= 32 ||
		     ( ~entity->singleClient & ( 1 << viewer->clientNum ) ) ) {
			return 0;
		}
	}

	if ( entity->flags & TEST_FLAG_BROADCAST ) {
		return 1;
	}

	if ( viewer->freeView && viewer->outsideView ) {
		return 0;
	}

	if ( !TestAreasConnected( viewer->areaFlood, entity->areaFlood1 ) &&
	     !TestAreasConnected( viewer->areaFlood, entity->areaFlood2 ) ) {
		return 0;
	}

	return SV_SpectatorVisibility_EntityClustersVisible(
		entity->numClusters, entity->clusters, entity->lastCluster,
		viewer->pvs ) ? 1 : 0;
}

static int TestCullViewer( int ( *visible )( const TestViewer *, const TestEntity * ),
	const TestViewer *viewer, const TestEntity *entities, int entityCount,
	int *output, int outputCapacity ) {
	int entityIndex;
	int outputCount = 0;

	for ( entityIndex = 0; entityIndex < entityCount; entityIndex++ ) {
		if ( visible( viewer, &entities[entityIndex] ) ) {
			CHECK( outputCount < outputCapacity );
			output[outputCount++] = entities[entityIndex].number;
		}
	}

	return outputCount;
}

static int TestCullAll( int ( *visible )( const TestViewer *, const TestEntity * ),
	const TestViewer *viewers, int viewerCount, const TestEntity *entities,
	int entityCount, int *output, int outputStride, int *counts ) {
	int viewerIndex;
	int total = 0;

	for ( viewerIndex = 0; viewerIndex < viewerCount; viewerIndex++ ) {
		counts[viewerIndex] = TestCullViewer( visible, &viewers[viewerIndex],
			entities, entityCount, output + viewerIndex * outputStride,
			outputStride );
		total += counts[viewerIndex];
	}

	return total;
}

static int TestHelperBoundaryAndPvs( void ) {
	vec3_t worldMins = { -100.0f, -100.0f, -100.0f };
	vec3_t worldMaxs = { 100.0f, 100.0f, 100.0f };
	vec3_t insidePoint = { 0.0f, 0.0f, 0.0f };
	vec3_t boundaryPoint = { 100.0f, 100.0f, 100.0f };
	vec3_t outsidePoint = { 101.0f, 0.0f, 0.0f };
	byte pvs[TEST_PVS_BYTES] = { 0 };
	int visibleClusters[] = { 7, 9 };
	int overflowCluster[] = { 2 };
	int missingOverflowCluster[] = { 2 };

	pvs[0] |= 1 << 7;
	pvs[1] |= 1 << 0;

	CHECK( SV_SpectatorVisibility_PointInBounds( insidePoint, worldMins, worldMaxs, 0.0f ) );
	CHECK( SV_SpectatorVisibility_PointInBounds( boundaryPoint, worldMins, worldMaxs, 0.0f ) );
	CHECK( !SV_SpectatorVisibility_PointInBounds( outsidePoint, worldMins, worldMaxs, 0.0f ) );
	CHECK( SV_SpectatorVisibility_ClusterInPVS( pvs, TEST_PVS_BYTES, 7 ) );
	CHECK( SV_SpectatorVisibility_ClusterInPVS( pvs, TEST_PVS_BYTES, 8 ) );
	CHECK( !SV_SpectatorVisibility_ClusterInPVS( pvs, TEST_PVS_BYTES, 9 ) );
	CHECK( SV_SpectatorVisibility_EntityClustersVisible( 2, visibleClusters, 0, pvs ) );
	CHECK( SV_SpectatorVisibility_EntityClustersVisible( 1, overflowCluster, 8, pvs ) );
	CHECK( !SV_SpectatorVisibility_EntityClustersVisible( 1, missingOverflowCluster, 6, pvs ) );
	CHECK( !SV_SpectatorVisibility_EntityClustersVisible( 0, visibleClusters, 0, pvs ) );
	CHECK( !SV_SpectatorVisibility_ClusterInPVS( NULL, TEST_PVS_BYTES, 0 ) );
	CHECK( !SV_SpectatorVisibility_ClusterInPVS( pvs, 0, 0 ) );

	return 0;
}

static int TestOutOfBoundsPolicy( void ) {
	TestEntity entities[6];
	TestViewer viewer;
	int output[16];
	int count;

	memset( entities, 0, sizeof( entities ) );
	memset( &viewer, 0, sizeof( viewer ) );

	entities[0].number = 10;
	entities[0].linked = 1;
	entities[0].areaFlood1 = 1;
	entities[0].numClusters = 1;
	entities[0].clusters[0] = 0;

	entities[1].number = 11;
	entities[1].linked = 1;
	entities[1].areaFlood1 = 1;
	entities[1].numClusters = 1;
	entities[1].clusters[0] = 1;

	entities[2].number = 12;
	entities[2].linked = 1;
	entities[2].flags = TEST_FLAG_BROADCAST;

	entities[3].number = 13;
	entities[3].linked = 1;
	entities[3].flags = TEST_FLAG_NOCLIENT;

	entities[4].number = 14;
	entities[4].linked = 1;
	entities[4].areaFlood1 = 2;
	entities[4].numClusters = 1;
	entities[4].clusters[0] = 2;

	entities[5].number = 15;
	entities[5].linked = 1;
	entities[5].areaFlood1 = 1;
	entities[5].numClusters = 1;
	entities[5].clusters[0] = 5;

	viewer.freeView = 1;
	viewer.clientNum = 0;
	viewer.areaFlood = 1;
	viewer.boundsMins[0] = -1000.0f;
	viewer.boundsMins[1] = -1000.0f;
	viewer.boundsMins[2] = -100.0f;
	viewer.boundsMaxs[0] = 1000.0f;
	viewer.boundsMaxs[1] = 1000.0f;
	viewer.boundsMaxs[2] = 500.0f;
	memset( viewer.pvs, 255, sizeof( viewer.pvs ) );

	viewer.origin[0] = 5000.0f;
	viewer.origin[1] = 0.0f;
	viewer.origin[2] = 0.0f;
	viewer.outsideView = 1;

	count = TestCullViewer( TestNewEntityVisible, &viewer, entities, 6, output, 16 );
	CHECK( count == 1 );
	CHECK( output[0] == 12 );

	viewer.freeView = 0;
	count = TestCullViewer( TestNewEntityVisible, &viewer, entities, 6, output, 16 );
	CHECK( count == 4 );
	CHECK( output[0] == 10 );
	CHECK( output[1] == 11 );
	CHECK( output[2] == 12 );
	CHECK( output[3] == 15 );

	viewer.freeView = 1;
	viewer.origin[0] = 0.0f;
	viewer.outsideView = 0;
	count = TestCullViewer( TestNewEntityVisible, &viewer, entities, 6, output, 16 );
	CHECK( count == 4 );
	CHECK( output[0] == 10 );
	CHECK( output[1] == 11 );
	CHECK( output[2] == 12 );
	CHECK( output[3] == 15 );

	return 0;
}

static void InitHundredViewerScene( void ) {
	int entityIndex;
	int viewerIndex;
	int clusterIndex;
	int cluster;

	testRandomState = 73030u;
	memset( testEntities, 0, sizeof( testEntities ) );
	memset( insideViewers, 0, sizeof( insideViewers ) );
	memset( outsideViewers, 0, sizeof( outsideViewers ) );

	for ( entityIndex = 0; entityIndex < TEST_ENTITY_COUNT; entityIndex++ ) {
		TestEntity *entity = &testEntities[entityIndex];

		entity->number = entityIndex;
		entity->linked = 1;
		entity->areaFlood1 = entityIndex % 4;
		entity->areaFlood2 = ( entityIndex + 1 ) % 4;

		if ( entityIndex == 900 ) {
			entity->flags = TEST_FLAG_BROADCAST;
			continue;
		}
		if ( entityIndex == 901 ) {
			entity->flags = TEST_FLAG_NOCLIENT;
			continue;
		}
		if ( entityIndex == 902 ) {
			entity->flags = TEST_FLAG_SINGLECLIENT;
			entity->singleClient = 7;
			continue;
		}

		if ( entityIndex % 17 == 0 ) {
			entity->numClusters = TEST_MAX_CLUSTERS;
			for ( clusterIndex = 0; clusterIndex < TEST_MAX_CLUSTERS; clusterIndex++ ) {
				entity->clusters[clusterIndex] =
					( entityIndex + clusterIndex * 17 ) % 256;
			}
			entity->lastCluster = 255;
		} else {
			entity->numClusters = 3;
			for ( clusterIndex = 0; clusterIndex < 3; clusterIndex++ ) {
				entity->clusters[clusterIndex] =
					( entityIndex + clusterIndex * 29 + TestRandom() % 7 ) % 256;
			}
			entity->lastCluster = 0;
		}
	}

	for ( viewerIndex = 0; viewerIndex < TEST_VIEWER_COUNT; viewerIndex++ ) {
		TestViewer *inside = &insideViewers[viewerIndex];
		TestViewer *outside = &outsideViewers[viewerIndex];

		inside->freeView = 1;
		outside->freeView = 1;
		inside->clientNum = viewerIndex;
		outside->clientNum = viewerIndex;
		inside->areaFlood = viewerIndex % 4;
		outside->areaFlood = viewerIndex % 4;
		inside->cluster = viewerIndex % 256;
		outside->cluster = viewerIndex % 256;

		for ( cluster = 0; cluster < 256; cluster++ ) {
			if ( ( cluster * 37 + viewerIndex * 11 ) % 5 < 2 ) {
				inside->pvs[cluster >> 3] |= 1 << ( cluster & 7 );
				outside->pvs[cluster >> 3] |= 1 << ( cluster & 7 );
			}
		}

		for ( int axis = 0; axis < 3; axis++ ) {
			inside->boundsMins[axis] = -2048.0f;
			inside->boundsMaxs[axis] = 2048.0f;
			outside->boundsMins[axis] = -2048.0f;
			outside->boundsMaxs[axis] = 2048.0f;
		}
		inside->boundsMins[2] = -128.0f;
		inside->boundsMaxs[2] = 1024.0f;
		outside->boundsMins[2] = -128.0f;
		outside->boundsMaxs[2] = 1024.0f;

		inside->origin[0] = -1800.0f + ( viewerIndex * 37 ) % 3600;
		inside->origin[1] = -1800.0f + ( viewerIndex * 53 ) % 3600;
		inside->origin[2] = ( viewerIndex * 17 ) % 800;

		outside->origin[0] = 4096.0f + viewerIndex * 16.0f;
		outside->origin[1] = -2048.0f + ( viewerIndex * 31 ) % 4096;
		outside->origin[2] = 0.0f;
		inside->outsideView = !SV_SpectatorVisibility_PointInBounds(
			inside->origin, inside->boundsMins, inside->boundsMaxs,
			SV_SPECTATOR_VIS_BOUND_EPSILON );
		outside->outsideView = !SV_SpectatorVisibility_PointInBounds(
			outside->origin, outside->boundsMins, outside->boundsMaxs,
			SV_SPECTATOR_VIS_BOUND_EPSILON );
	}
}

static int TestHundredSpectatorCorrectness( void ) {
	int viewerIndex;
	int entityIndex;

	InitHundredViewerScene();

	TestCullAll( TestLegacyEntityVisible, insideViewers, TEST_VIEWER_COUNT,
		testEntities, TEST_ENTITY_COUNT, &legacyOutput[0][0],
		TEST_ENTITY_COUNT, legacyCounts );
	TestCullAll( TestNewEntityVisible, insideViewers, TEST_VIEWER_COUNT,
		testEntities, TEST_ENTITY_COUNT, &newOutput[0][0],
		TEST_ENTITY_COUNT, newCounts );

	for ( viewerIndex = 0; viewerIndex < TEST_VIEWER_COUNT; viewerIndex++ ) {
		CHECK( legacyCounts[viewerIndex] == newCounts[viewerIndex] );
		for ( entityIndex = 0; entityIndex < legacyCounts[viewerIndex]; entityIndex++ ) {
			CHECK( legacyOutput[viewerIndex][entityIndex] ==
				newOutput[viewerIndex][entityIndex] );
		}
	}

	TestCullAll( TestNewEntityVisible, outsideViewers, TEST_VIEWER_COUNT,
		testEntities, TEST_ENTITY_COUNT, &newOutput[0][0],
		TEST_ENTITY_COUNT, newCounts );

	for ( viewerIndex = 0; viewerIndex < TEST_VIEWER_COUNT; viewerIndex++ ) {
		CHECK( newCounts[viewerIndex] == 1 );
		CHECK( newOutput[viewerIndex][0] == 900 );
	}

	return 0;
}

static int TestHundredSpectatorPerformance( void ) {
	double legacySamples[TEST_BENCH_SAMPLES];
	double newSamples[TEST_BENCH_SAMPLES];
	int sampleIndex;
	int warmupIndex;
	volatile int sink = 0;
	double legacyMedian;
	double newMedian;
	double ratio;
	double outsideStart;
	double outsideElapsed;

	for ( warmupIndex = 0; warmupIndex < 10; warmupIndex++ ) {
		TestCullAll( TestLegacyEntityVisible, insideViewers, TEST_VIEWER_COUNT,
			testEntities, TEST_ENTITY_COUNT, &legacyOutput[0][0],
			TEST_ENTITY_COUNT, legacyCounts );
		TestCullAll( TestNewEntityVisible, insideViewers, TEST_VIEWER_COUNT,
			testEntities, TEST_ENTITY_COUNT, &newOutput[0][0],
			TEST_ENTITY_COUNT, newCounts );
	}

	for ( sampleIndex = 0; sampleIndex < TEST_BENCH_SAMPLES; sampleIndex++ ) {
		double start = TestNowMs();
		TestCullAll( TestLegacyEntityVisible, insideViewers, TEST_VIEWER_COUNT,
			testEntities, TEST_ENTITY_COUNT, &legacyOutput[0][0],
			TEST_ENTITY_COUNT, legacyCounts );
		legacySamples[sampleIndex] = TestNowMs() - start;

		start = TestNowMs();
		TestCullAll( TestNewEntityVisible, insideViewers, TEST_VIEWER_COUNT,
			testEntities, TEST_ENTITY_COUNT, &newOutput[0][0],
			TEST_ENTITY_COUNT, newCounts );
		newSamples[sampleIndex] = TestNowMs() - start;

		sink += legacyCounts[sampleIndex % TEST_VIEWER_COUNT] +
			newCounts[sampleIndex % TEST_VIEWER_COUNT];
	}

	outsideStart = TestNowMs();
	TestCullAll( TestNewEntityVisible, outsideViewers, TEST_VIEWER_COUNT,
		testEntities, TEST_ENTITY_COUNT, &newOutput[0][0],
		TEST_ENTITY_COUNT, newCounts );
	outsideElapsed = TestNowMs() - outsideStart;

	legacyMedian = TestMedianMs( legacySamples, TEST_BENCH_SAMPLES );
	newMedian = TestMedianMs( newSamples, TEST_BENCH_SAMPLES );
	ratio = newMedian / legacyMedian;

	printf( "100 spectators x %d entities inside-view cull: "
		"legacy %.4f ms/frame-batch, new %.4f ms/frame-batch, ratio %.4f\n",
	TEST_ENTITY_COUNT, legacyMedian, newMedian, ratio );
	printf( "100 outside spectators strict cull: %.4f ms/frame-batch\n", outsideElapsed );
	printf( "checksum sink: %d\n", (int)sink );

	CHECK( newMedian <= legacyMedian * 1.10 + 0.000001 );
	CHECK( newMedian < 5.0 );
	CHECK( outsideElapsed < 5.0 );

	return 0;
}

int main( void ) {
	CHECK( TestHelperBoundaryAndPvs() == 0 );
	CHECK( TestOutOfBoundsPolicy() == 0 );
	CHECK( TestHundredSpectatorCorrectness() == 0 );
	CHECK( TestHundredSpectatorPerformance() == 0 );
	puts( "spectator visibility tests passed" );
	return 0;
}
