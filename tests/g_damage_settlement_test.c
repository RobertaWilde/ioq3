#define _POSIX_C_SOURCE 200809L

#include "game/g_local.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

level_locals_t	level;
gentity_t		g_entities[MAX_GENTITIES];

vmCvar_t	g_friendlyFire;
vmCvar_t	g_gametype;
vmCvar_t	g_knockback;
vmCvar_t	g_debugDamage;

static int		dieCounts[MAX_GENTITIES];
static int		painCounts[MAX_GENTITIES];
static int		healAmount;
static int		lastKiller[MAX_GENTITIES];

static void TestDie( gentity_t *self, gentity_t *inflictor, gentity_t *attacker,
					 int damage, int mod ) {
	(void)inflictor;
	(void)damage;
	(void)mod;
	dieCounts[self->s.number]++;
	lastKiller[self->s.number] = attacker ? attacker->s.number : ENTITYNUM_WORLD;
}

static void TestPain( gentity_t *self, gentity_t *attacker, int damage ) {
	(void)attacker;
	(void)damage;
	painCounts[self->s.number]++;
	if ( healAmount ) {
		self->health += healAmount;
	}
}

qboolean OnSameTeam( gentity_t *ent1, gentity_t *ent2 ) {
	(void)ent1;
	(void)ent2;
	return qfalse;
}

void Team_CheckHurtCarrier( gentity_t *targ, gentity_t *attacker ) {
	(void)targ;
	(void)attacker;
}

void G_AddEvent( gentity_t *ent, int event, int eventParm ) {
	(void)ent;
	(void)event;
	(void)eventParm;
}

void G_Printf( const char *fmt, ... ) {
	va_list ap;

	va_start( ap, fmt );
	vprintf( fmt, ap );
	va_end( ap );
}

float VectorNormalize( vec3_t v ) {
	float length = sqrt( v[0] * v[0] + v[1] * v[1] + v[2] * v[2] );

	if ( length ) {
		v[0] /= length;
		v[1] /= length;
		v[2] /= length;
	}
	return length;
}

static void ResetWorld( void ) {
	memset( &level, 0, sizeof( level ) );
	memset( g_entities, 0, sizeof( g_entities ) );
	memset( dieCounts, 0, sizeof( dieCounts ) );
	memset( painCounts, 0, sizeof( painCounts ) );
	memset( lastKiller, 0, sizeof( lastKiller ) );

	healAmount = 0;
	level.num_entities = MAX_GENTITIES;
	level.framenum = 1;
	level.time = 100;
	g_friendlyFire.integer = 1;
	g_knockback.value = 0;
	g_debugDamage.integer = 0;
	g_gametype.integer = GT_FFA;
	G_DamageSettlementBegin();
}

static gentity_t *MakeEntity( int number, int health ) {
	gentity_t *ent = &g_entities[number];

	memset( ent, 0, sizeof( *ent ) );
	ent->inuse = qtrue;
	ent->s.number = number;
	ent->spawnSerial = ++level.entitySpawnSerial;
	ent->health = health;
	ent->takedamage = qtrue;
	ent->die = TestDie;
	ent->pain = TestPain;
	return ent;
}

static void QueueDamage( gentity_t *target, gentity_t *attacker, int damage ) {
	vec3_t dir = { 1, 0, 0 };

	G_Damage( target, attacker, attacker, dir, target->r.currentOrigin,
		damage, 0, MOD_MACHINEGUN );
}

static int TestDeterministicOrder( void ) {
	gentity_t	*target;
	gentity_t	*attackerLow;
	gentity_t	*attackerHigh;

	ResetWorld();
	target = MakeEntity( 10, 10 );
	attackerLow = MakeEntity( 3, 100 );
	attackerHigh = MakeEntity( 5, 100 );

	QueueDamage( target, attackerHigh, 10 );
	QueueDamage( target, attackerLow, 10 );

	// Force a sequence-key tie so the secondary attacker ID decides the order.
	level.damageSettlements[0].order.sequence = 7;
	level.damageSettlements[1].order.sequence = 7;
	G_SettleDamage();

	if ( level.damageSettlements[0].order.attacker != 3 ) {
		printf( "FAIL: attacker tie-break order\n" );
		return 1;
	}
	if ( level.damageSettlements[0].result != DAMAGE_SETTLEMENT_KILLED
		|| level.damageSettlements[1].result != DAMAGE_SETTLEMENT_ALREADY_DEAD ) {
		printf( "FAIL: deterministic death result\n" );
		return 1;
	}
	if ( lastKiller[10] != 3 || dieCounts[10] != 1 ) {
		printf( "FAIL: deterministic killer/death count\n" );
		return 1;
	}

	return 0;
}

static int TestSameAttackerMultipleHits( void ) {
	gentity_t	*target;
	gentity_t	*attacker;
	int			i;

	ResetWorld();
	target = MakeEntity( 11, 100 );
	attacker = MakeEntity( 4, 100 );

	for ( i = 0; i < 3; i++ ) {
		QueueDamage( target, attacker, 30 );
	}
	G_SettleDamage();

	if ( target->health != 10 || dieCounts[11] != 0 ) {
		printf( "FAIL: repeated hits health=%i deaths=%i\n", target->health, dieCounts[11] );
		return 1;
	}
	for ( i = 0; i < 3; i++ ) {
		if ( level.damageSettlements[i].result != DAMAGE_SETTLEMENT_APPLIED
			|| level.damageSettlements[i].aliveAfter != qtrue ) {
			printf( "FAIL: repeated hit result at %i\n", i );
			return 1;
		}
	}

	return 0;
}

static int TestHealDuringSettlement( void ) {
	gentity_t	*target;
	gentity_t	*attacker;

	ResetWorld();
	target = MakeEntity( 12, 100 );
	attacker = MakeEntity( 6, 100 );
	healAmount = 50;

	QueueDamage( target, attacker, 60 );
	QueueDamage( target, attacker, 80 );
	G_SettleDamage();

	if ( target->health != 60 || dieCounts[12] != 0 || painCounts[12] != 2 ) {
		printf( "FAIL: heal during settlement health=%i deaths=%i pains=%i\n",
			target->health, dieCounts[12], painCounts[12] );
		return 1;
	}
	if ( level.damageSettlements[1].healthBefore != 90
		|| level.damageSettlements[1].result != DAMAGE_SETTLEMENT_APPLIED ) {
		printf( "FAIL: healed health not visible to next item\n" );
		return 1;
	}

	return 0;
}

static int TestTwoTargetsDie( void ) {
	gentity_t	*targetA;
	gentity_t	*targetB;
	gentity_t	*attacker;

	ResetWorld();
	targetA = MakeEntity( 13, 5 );
	targetB = MakeEntity( 14, 1 );
	attacker = MakeEntity( 7, 100 );

	QueueDamage( targetA, attacker, 10 );
	QueueDamage( targetB, attacker, 10 );
	G_SettleDamage();

	if ( dieCounts[13] != 1 || dieCounts[14] != 1 ) {
		printf( "FAIL: two-target death counts %i/%i\n", dieCounts[13], dieCounts[14] );
		return 1;
	}
	if ( level.damageSettlements[0].result != DAMAGE_SETTLEMENT_KILLED
		|| level.damageSettlements[1].result != DAMAGE_SETTLEMENT_KILLED ) {
		printf( "FAIL: two-target results\n" );
		return 1;
	}

	return 0;
}

static int TestDestroyedTargetReference( void ) {
	gentity_t	*oldTarget;
	gentity_t	*newTarget;
	gentity_t	*attacker;
	int			oldSerial;

	ResetWorld();
	oldTarget = MakeEntity( 15, 50 );
	attacker = MakeEntity( 8, 100 );
	oldSerial = oldTarget->spawnSerial;

	QueueDamage( oldTarget, attacker, 25 );

	// Recycle the exact slot before settlement.
	newTarget = MakeEntity( 15, 50 );
	if ( newTarget->spawnSerial == oldSerial ) {
		newTarget->spawnSerial++;
	}
	G_SettleDamage();

	if ( level.damageSettlements[0].result != DAMAGE_SETTLEMENT_TARGET_GONE ) {
		printf( "FAIL: stale entity result %i\n", level.damageSettlements[0].result );
		return 1;
	}
	if ( newTarget->health != 50 ) {
		printf( "FAIL: recycled entity received stale damage\n" );
		return 1;
	}

	return 0;
}

static double NowMilliseconds( void ) {
	struct timespec ts;

	clock_gettime( CLOCK_MONOTONIC, &ts );
	return ts.tv_sec * 1000.0 + ts.tv_nsec / 1000000.0;
}

static int TestPerformance( void ) {
	gentity_t	*target;
	gentity_t	*attacker;
	double		start, elapsed;
	int			i;

	ResetWorld();
	target = MakeEntity( 16, 100000 );
	attacker = MakeEntity( 9, 100 );

	start = NowMilliseconds();
	for ( i = 0; i < 200; i++ ) {
		QueueDamage( target, attacker, 1 );
	}
	G_SettleDamage();
	elapsed = NowMilliseconds() - start;

	if ( target->health != 99800 || dieCounts[16] != 0 ) {
		printf( "FAIL: perf settlement result health=%i\n", target->health );
		return 1;
	}
	if ( elapsed > 0.2 ) {
		printf( "FAIL: 200 settlements took %.3f ms\n", elapsed );
		return 1;
	}

	printf( "200 settlements: %.3f ms\n", elapsed );
	return 0;
}

int main( void ) {
	int failures = 0;

	failures += TestDeterministicOrder();
	failures += TestSameAttackerMultipleHits();
	failures += TestHealDuringSettlement();
	failures += TestTwoTargetsDie();
	failures += TestDestroyedTargetReference();
	failures += TestPerformance();

	if ( failures ) {
		printf( "%i test(s) failed\n", failures );
		return 1;
	}

	printf( "all damage settlement tests passed\n" );
	return 0;
}
