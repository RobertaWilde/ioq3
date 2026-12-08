#define _POSIX_C_SOURCE 200809L

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "qcommon/entity_creation_order.h"
#include "game/bg_public.h"

#define JOIN_COUNT				50
#define CHAIN_COUNT				50
#define ROOM_ENTITY_COUNT		(CHAIN_COUNT * 3)
#define BENCH_WARMUP_SAMPLES	4
#define BENCH_SAMPLES			24
#define BENCH_REPEATS			8
#define BENCH_ENTITY_WORK_BYTES	256

#define CHECK( condition ) do { \
	if ( !( condition ) ) { \
		fprintf( stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition ); \
		return 1; \
	} \
} while ( 0 )

typedef struct {
	entity_creation_ledger_t	ledger;
	int							createdNumbers[ROOM_ENTITY_COUNT];
	int							createdCount;
} JoinSimulation;

static JoinSimulation joinSimulations[JOIN_COUNT];
static entityState_t roomStates[ROOM_ENTITY_COUNT];
static entityState_t shuffledBatch[ROOM_ENTITY_COUNT];
static entityState_t wireBatch[ROOM_ENTITY_COUNT];
static volatile int testChecksumSink;

static double TestNowMilliseconds( void ) {
	struct timespec timestamp;

	clock_gettime( CLOCK_MONOTONIC, &timestamp );
	return (double)timestamp.tv_sec * 1000.0 +
		(double)timestamp.tv_nsec / 1000000.0;
}

static double TestCpuMilliseconds( void ) {
	struct timespec timestamp;

	clock_gettime( CLOCK_THREAD_CPUTIME_ID, &timestamp );
	return (double)timestamp.tv_sec * 1000.0 +
		(double)timestamp.tv_nsec / 1000000.0;
}

static int TestDoubleCompare( const void *leftValue, const void *rightValue ) {
	double left = *(const double *)leftValue;
	double right = *(const double *)rightValue;

	if ( left < right ) {
		return -1;
	}
	if ( left > right ) {
		return 1;
	}
	return 0;
}

static double TestMedianMilliseconds( double *samples, int count ) {
	qsort( samples, (size_t)count, sizeof( samples[0] ), TestDoubleCompare );
	return samples[count / 2];
}

static unsigned int TestRandomNext( unsigned int *state ) {
	*state = *state * 1664525u + 1013904223u;
	return *state;
}

static qboolean RecordCreatedEntity( void *userData, int entityNumber,
	const entityState_t *state ) {
	JoinSimulation *simulation = (JoinSimulation *)userData;

	( void )state;
	( void )entityNumber;
	if ( simulation->createdCount >= ROOM_ENTITY_COUNT ) {
		return qfalse;
	}
	simulation->createdNumbers[simulation->createdCount++] = entityNumber;
	return qtrue;
}

static void BuildRoomScene( void ) {
	unsigned int randomState = 73036u;
	int permutation[ROOM_ENTITY_COUNT];
	int chainIndex;
	int entityIndex;
	int swapIndex;
	entityState_t temporaryState;

	Com_Memset( roomStates, 0, sizeof( roomStates ) );

	for ( chainIndex = 0; chainIndex < CHAIN_COUNT; chainIndex++ ) {
		int unitIndex = chainIndex;
		int gunIndex = CHAIN_COUNT + chainIndex;
		int bulletIndex = CHAIN_COUNT * 2 + chainIndex;
		int unitNumber = chainIndex;
		int gunNumber = 100 + chainIndex;
		int bulletNumber = 200 + chainIndex;

		roomStates[unitIndex].number = unitNumber;
		roomStates[unitIndex].eType = ET_PLAYER;
		roomStates[unitIndex].clientNum = chainIndex;

		roomStates[gunIndex].number = gunNumber;
		roomStates[gunIndex].eType = ET_ITEM;
		roomStates[gunIndex].otherEntityNum = unitNumber;

		roomStates[bulletIndex].number = bulletNumber;
		roomStates[bulletIndex].eType = ET_MISSILE;
		roomStates[bulletIndex].event = EV_BULLET_HIT_FLESH;
		roomStates[bulletIndex].otherEntityNum = gunNumber;
		roomStates[bulletIndex].eventParm = unitNumber;
	}

	for ( entityIndex = 0; entityIndex < ROOM_ENTITY_COUNT; entityIndex++ ) {
		permutation[entityIndex] = entityIndex;
		wireBatch[entityIndex] = roomStates[entityIndex];
	}

	for ( entityIndex = ROOM_ENTITY_COUNT - 1; entityIndex > 0; entityIndex-- ) {
		swapIndex = (int)( TestRandomNext( &randomState ) % (unsigned int)( entityIndex + 1 ) );
		int temporaryIndex = permutation[entityIndex];
		permutation[entityIndex] = permutation[swapIndex];
		permutation[swapIndex] = temporaryIndex;
	}

	for ( entityIndex = 0; entityIndex < ROOM_ENTITY_COUNT; entityIndex++ ) {
		shuffledBatch[entityIndex] = roomStates[permutation[entityIndex]];
	}

	/* Sort the numeric wire order explicitly with insertion sort. */
	for ( entityIndex = 1; entityIndex < ROOM_ENTITY_COUNT; entityIndex++ ) {
		temporaryState = wireBatch[entityIndex];
		swapIndex = entityIndex;
		while ( swapIndex > 0 && wireBatch[swapIndex - 1].number > temporaryState.number ) {
			wireBatch[swapIndex] = wireBatch[swapIndex - 1];
			swapIndex--;
		}
		wireBatch[swapIndex] = temporaryState;
	}
}

static int TestOrderingBoundaryRules( void ) {
	entityState_t orderedStates[3];
	entityState_t specialStates[2];
	entityState_t missingStates[1];
	entityState_t duplicateStates[2];
	entityState_t cycleStates[2];
	entityState_t selfState[1];
	entity_creation_plan_t plan;
	int missingNumber;

	Com_Memset( orderedStates, 0, sizeof( orderedStates ) );
	for ( int stateIndex = 0; stateIndex < 3; stateIndex++ ) {
		orderedStates[stateIndex].otherEntityNum = ENTITYNUM_NONE;
		orderedStates[stateIndex].otherEntityNum2 = ENTITYNUM_NONE;
		orderedStates[stateIndex].groundEntityNum = ENTITYNUM_NONE;
	}
	orderedStates[0].number = 400;
	orderedStates[0].otherEntityNum = 300;
	orderedStates[0].event = EV_BULLET_HIT_FLESH;
	orderedStates[0].eventParm = 100;
	orderedStates[1].number = 300;
	orderedStates[2].number = 100;

	CHECK( EntityCreationOrder_BuildStates( orderedStates, 3, &plan ) ==
		ENTITY_CREATION_ORDER_OK );
	CHECK( plan.count == 3 );
	CHECK( orderedStates[plan.indices[0]].number == 100 );
	CHECK( orderedStates[plan.indices[1]].number == 300 );
	CHECK( orderedStates[plan.indices[2]].number == 400 );
	CHECK( EntityCreationOrder_ValidateBatchReferences( orderedStates, 3,
		&missingNumber ) == ENTITY_CREATION_ORDER_OK );

	Com_Memset( specialStates, 0, sizeof( specialStates ) );
	specialStates[0].number = 1;
	specialStates[0].otherEntityNum = -1;
	specialStates[0].otherEntityNum2 = ENTITYNUM_NONE;
	specialStates[0].groundEntityNum = ENTITYNUM_WORLD;
	specialStates[1].number = 2;
	CHECK( EntityCreationOrder_BuildStates( specialStates, 2, &plan ) ==
		ENTITY_CREATION_ORDER_OK );
	CHECK( plan.indices[0] == 0 );
	CHECK( plan.indices[1] == 1 );

	Com_Memset( missingStates, 0, sizeof( missingStates ) );
	missingStates[0].number = 1;
	missingStates[0].otherEntityNum = 900;
	CHECK( EntityCreationOrder_BuildStates( missingStates, 1, &plan ) ==
		ENTITY_CREATION_ORDER_OK );
	CHECK( EntityCreationOrder_ValidateBatchReferences( missingStates, 1,
		&missingNumber ) == ENTITY_CREATION_ORDER_MISSING );
	CHECK( missingNumber == 900 );

	Com_Memset( duplicateStates, 0, sizeof( duplicateStates ) );
	duplicateStates[0].number = 7;
	duplicateStates[1].number = 7;
	CHECK( EntityCreationOrder_BuildStates( duplicateStates, 2, &plan ) ==
		ENTITY_CREATION_ORDER_DUPLICATE );
	CHECK( plan.offendingNumber == 7 );

	Com_Memset( cycleStates, 0, sizeof( cycleStates ) );
	cycleStates[0].number = 10;
	cycleStates[0].otherEntityNum = 11;
	cycleStates[1].number = 11;
	cycleStates[1].otherEntityNum = 10;
	CHECK( EntityCreationOrder_BuildStates( cycleStates, 2, &plan ) ==
		ENTITY_CREATION_ORDER_CYCLE );
	CHECK( plan.offendingNumber == 10 );

	Com_Memset( selfState, 0, sizeof( selfState ) );
	selfState[0].number = 5;
	selfState[0].otherEntityNum = 5;
	CHECK( EntityCreationOrder_BuildStates( selfState, 1, &plan ) ==
		ENTITY_CREATION_ORDER_OK );
	CHECK( plan.count == 1 && plan.indices[0] == 0 );

	CHECK( EntityCreationOrder_BuildStates( orderedStates,
		ENTITY_CREATION_ORDER_MAX_BATCH + 1, &plan ) ==
		ENTITY_CREATION_ORDER_INVALID );

	return 0;
}

static int TestFiftyJoinBurst( void ) {
	int positionByNumber[MAX_GENTITIES];
	int joinIndex;
	int entityIndex;
	int referenceIndex;
	int sequenceIndex;
	entity_creation_plan_t expectedPlan;
	entity_creation_node_t referenceNode;
	double burstStart;
	double burstElapsed;
	int totalCreated = 0;

	BuildRoomScene();

	burstStart = TestNowMilliseconds();
	for ( joinIndex = 0; joinIndex < JOIN_COUNT; joinIndex++ ) {
		JoinSimulation *simulation = &joinSimulations[joinIndex];
		entity_creation_order_status_t status;

		EntityCreationLedger_Init( &simulation->ledger, joinIndex + 1 );
		simulation->createdCount = 0;

		status = EntityCreationOrder_ApplyStates( shuffledBatch, ROOM_ENTITY_COUNT,
			&simulation->ledger, simulation, RecordCreatedEntity );
		CHECK( status == ENTITY_CREATION_ORDER_OK );
		CHECK( simulation->ledger.createdCount == ROOM_ENTITY_COUNT );
		CHECK( simulation->ledger.duplicateCount == 0 );
		CHECK( simulation->createdCount == ROOM_ENTITY_COUNT );
		totalCreated += simulation->createdCount;

		for ( entityIndex = 0; entityIndex < ROOM_ENTITY_COUNT; entityIndex++ ) {
			int number = shuffledBatch[entityIndex].number;
			CHECK( simulation->ledger.created[number] != 0 );
		}

		CHECK( EntityCreationOrder_BuildStates( shuffledBatch, ROOM_ENTITY_COUNT,
			&expectedPlan ) == ENTITY_CREATION_ORDER_OK );
		for ( sequenceIndex = 0; sequenceIndex < expectedPlan.count; sequenceIndex++ ) {
			int stateIndex = expectedPlan.indices[sequenceIndex];
			CHECK( simulation->createdNumbers[sequenceIndex] ==
				shuffledBatch[stateIndex].number );
		}

		Com_Memset( positionByNumber, -1, sizeof( positionByNumber ) );
		for ( sequenceIndex = 0; sequenceIndex < simulation->createdCount; sequenceIndex++ ) {
			positionByNumber[simulation->createdNumbers[sequenceIndex]] = sequenceIndex;
		}

		for ( entityIndex = 0; entityIndex < ROOM_ENTITY_COUNT; entityIndex++ ) {
			int ownerPosition;
			int entityPosition;
			EntityCreationOrder_CollectStateReferences( &shuffledBatch[entityIndex],
				&referenceNode );
			entityPosition = positionByNumber[shuffledBatch[entityIndex].number];
			CHECK( entityPosition >= 0 );

			for ( referenceIndex = 0; referenceIndex < referenceNode.referenceCount;
				referenceIndex++ ) {
				int reference = referenceNode.references[referenceIndex];
				if ( !EntityCreationOrder_IsNormalNumber( reference ) ||
					positionByNumber[reference] < 0 ) {
					continue;
				}
				ownerPosition = positionByNumber[reference];
				CHECK( ownerPosition < entityPosition );
			}
		}
	}
	burstElapsed = TestNowMilliseconds() - burstStart;

	CHECK( totalCreated == JOIN_COUNT * ROOM_ENTITY_COUNT );

	for ( joinIndex = 0; joinIndex < JOIN_COUNT; joinIndex++ ) {
		JoinSimulation *simulation = &joinSimulations[joinIndex];
		entity_creation_order_status_t status;
		int callbackCountBeforeReplay = simulation->createdCount;

		status = EntityCreationOrder_ApplyStates( shuffledBatch, ROOM_ENTITY_COUNT,
			&simulation->ledger, simulation, RecordCreatedEntity );
		CHECK( status == ENTITY_CREATION_ORDER_OK );
		CHECK( simulation->createdCount == callbackCountBeforeReplay );
		CHECK( simulation->createdCount == ROOM_ENTITY_COUNT );
		CHECK( simulation->ledger.createdCount == ROOM_ENTITY_COUNT );
		CHECK( simulation->ledger.duplicateCount == ROOM_ENTITY_COUNT );
	}

	printf( "50 simultaneous joins x %d entities: %d creations in %.4f ms\n",
		ROOM_ENTITY_COUNT, totalCreated, burstElapsed );
	return 0;
}

static unsigned int TestEntitySyncWork( const entityState_t *state, unsigned int hashValue ) {
	unsigned char workBuffer[BENCH_ENTITY_WORK_BYTES];
	const unsigned char *stateBytes = (const unsigned char *)state;
	int byteIndex;

	for ( byteIndex = 0; byteIndex < BENCH_ENTITY_WORK_BYTES; byteIndex++ ) {
		workBuffer[byteIndex] = (unsigned char)(
			stateBytes[byteIndex % (int)sizeof( entityState_t )] ^
			( byteIndex * 37 + state->number ) );
	}
	for ( byteIndex = 0; byteIndex < BENCH_ENTITY_WORK_BYTES; byteIndex++ ) {
		hashValue ^= workBuffer[byteIndex];
		hashValue *= 16777619u;
	}
	return hashValue;
}

static double RunLegacySyncBurst( const entityState_t *batch, int count ) {
	entityState_t copiedStates[ROOM_ENTITY_COUNT];
	unsigned int hashValue = 2166136261u;
	double startMilliseconds = TestCpuMilliseconds();
	int joinIndex;
	int entityIndex;
	int repeatIndex;

	for ( repeatIndex = 0; repeatIndex < BENCH_REPEATS; repeatIndex++ ) {
	for ( joinIndex = 0; joinIndex < JOIN_COUNT; joinIndex++ ) {
		for ( entityIndex = 0; entityIndex < count; entityIndex++ ) {
			copiedStates[entityIndex] = batch[entityIndex];
			hashValue = TestEntitySyncWork( &copiedStates[entityIndex], hashValue );
		}
	}
	}

	testChecksumSink += (int)( hashValue & 0x7fffffff );
	return TestCpuMilliseconds() - startMilliseconds;
}

static double RunOrderedSyncBurst( const entityState_t *batch, int count ) {
	entityState_t copiedStates[ROOM_ENTITY_COUNT];
	entity_creation_plan_t plan;
	unsigned int hashValue = 2166136261u;
	double startMilliseconds = TestCpuMilliseconds();
	int joinIndex;
	int orderIndex;
	int repeatIndex;

	for ( repeatIndex = 0; repeatIndex < BENCH_REPEATS; repeatIndex++ ) {
	for ( joinIndex = 0; joinIndex < JOIN_COUNT; joinIndex++ ) {
		if ( EntityCreationOrder_BuildStates( batch, count, &plan ) !=
			ENTITY_CREATION_ORDER_OK ) {
			fprintf( stderr, "FAIL: ordered benchmark plan failed\n" );
			return -1.0;
		}

		for ( orderIndex = 0; orderIndex < plan.count; orderIndex++ ) {
			int stateIndex = plan.indices[orderIndex];
			copiedStates[orderIndex] = batch[stateIndex];
			hashValue = TestEntitySyncWork( &copiedStates[orderIndex], hashValue );
		}
	}
	}

	testChecksumSink += (int)( hashValue & 0x7fffffff );
	return TestCpuMilliseconds() - startMilliseconds;
}

static int TestJoinSynchronizationPerformance( void ) {
	double legacySamples[BENCH_SAMPLES];
	double orderedSamples[BENCH_SAMPLES];
	double legacyMedian;
	double orderedMedian;
	double ratio;
	int sampleIndex;
	int warmupIndex;

	for ( warmupIndex = 0; warmupIndex < BENCH_WARMUP_SAMPLES; warmupIndex++ ) {
		(void)RunLegacySyncBurst( wireBatch, ROOM_ENTITY_COUNT );
		(void)RunOrderedSyncBurst( wireBatch, ROOM_ENTITY_COUNT );
	}

	for ( sampleIndex = 0; sampleIndex < BENCH_SAMPLES; sampleIndex++ ) {
		legacySamples[sampleIndex] = RunLegacySyncBurst( wireBatch, ROOM_ENTITY_COUNT );
		orderedSamples[sampleIndex] = RunOrderedSyncBurst( wireBatch, ROOM_ENTITY_COUNT );
	}

	for ( sampleIndex = 0; sampleIndex < BENCH_SAMPLES; sampleIndex++ ) {
		CHECK( legacySamples[sampleIndex] >= 0.0 );
		CHECK( orderedSamples[sampleIndex] > 0.0 );
	}

	legacyMedian = TestMedianMilliseconds( legacySamples, BENCH_SAMPLES );
	orderedMedian = TestMedianMilliseconds( orderedSamples, BENCH_SAMPLES );
	ratio = orderedMedian / legacyMedian;

	printf( "50 joins sync CPU benchmark: legacy %.4f ms, ordered %.4f ms, ratio %.4f\n",
		legacyMedian, orderedMedian, ratio );
	printf( "benchmark sample covers %d repeated 50-join bursts\n", BENCH_REPEATS );
	printf( "performance checksum sink: %d\n", testChecksumSink );

	CHECK( orderedMedian <= legacyMedian * 1.10 + 0.000001 );
	CHECK( orderedMedian < 100.0 );
	return 0;
}

int main( void ) {
	CHECK( TestOrderingBoundaryRules() == 0 );
	CHECK( TestFiftyJoinBurst() == 0 );
	CHECK( TestJoinSynchronizationPerformance() == 0 );
	puts( "entity creation order tests passed" );
	return 0;
}
