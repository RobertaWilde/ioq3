/*
===========================================================================
Copyright (C) 1999-2005 Id Software, Inc.

This file is part of Quake III Arena source code.

Quake III Arena source code is free software; you can redistribute it
and/or modify it under the terms of the GNU General Public License as
published by the Free Software Foundation; either version 2 of the License,
or (at your option) any later version.

Quake III Arena source code is distributed in the hope that it will be
useful, but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with Quake III Arena source code; if not, write to the Free Software
Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA  02110-1301  USA
===========================================================================
*/

#include <string.h>

#include "entity_delta.h"

// using the stringizing operator to save typing...
#define NETF(x) #x,(size_t)&((entityState_t*)0)->x

netField_t entityStateFields[] =
{
{ NETF(pos.trTime), 32 },
{ NETF(pos.trBase[0]), 0 },
{ NETF(pos.trBase[1]), 0 },
{ NETF(pos.trDelta[0]), 0 },
{ NETF(pos.trDelta[1]), 0 },
{ NETF(pos.trBase[2]), 0 },
{ NETF(apos.trBase[1]), 0 },
{ NETF(pos.trDelta[2]), 0 },
{ NETF(apos.trBase[0]), 0 },
{ NETF(event), 10 },
{ NETF(angles2[1]), 0 },
{ NETF(eType), 8 },
{ NETF(torsoAnim), 8 },
{ NETF(eventParm), 8 },
{ NETF(legsAnim), 8 },
{ NETF(groundEntityNum), GENTITYNUM_BITS },
{ NETF(pos.trType), 8 },
{ NETF(eFlags), 19 },
{ NETF(otherEntityNum), GENTITYNUM_BITS },
{ NETF(weapon), 8 },
{ NETF(clientNum), 8 },
{ NETF(angles[1]), 0 },
{ NETF(pos.trDuration), 32 },
{ NETF(apos.trType), 8 },
{ NETF(origin[0]), 0 },
{ NETF(origin[1]), 0 },
{ NETF(origin[2]), 0 },
{ NETF(solid), 24 },
{ NETF(powerups), MAX_POWERUPS },
{ NETF(modelindex), 8 },
{ NETF(otherEntityNum2), GENTITYNUM_BITS },
{ NETF(loopSound), 8 },
{ NETF(generic1), 8 },
{ NETF(origin2[2]), 0 },
{ NETF(origin2[0]), 0 },
{ NETF(origin2[1]), 0 },
{ NETF(modelindex2), 8 },
{ NETF(angles[0]), 0 },
{ NETF(time), 32 },
{ NETF(apos.trTime), 32 },
{ NETF(apos.trDuration), 32 },
{ NETF(apos.trBase[2]), 0 },
{ NETF(apos.trDelta[0]), 0 },
{ NETF(apos.trDelta[1]), 0 },
{ NETF(apos.trDelta[2]), 0 },
{ NETF(time2), 32 },
{ NETF(angles[2]), 0 },
{ NETF(angles2[0]), 0 },
{ NETF(angles2[2]), 0 },
{ NETF(constantLight), 32 },
{ NETF(frame), 16 }
};

const int entityStateFieldCount = ARRAY_LEN( entityStateFields );

static qboolean ED_ValidEntityNumber( int number ) {
	return number >= 0 && number < MAX_GENTITIES ? qtrue : qfalse;
}

void ED_TableClear( entityDeltaTable_t *table ) {
	memset( table, 0, sizeof( *table ) );
}

void ED_TableStartFrame( entityDeltaTable_t *table ) {
	int i;

	for ( i = 0; i < MAX_GENTITIES; i++ ) {
		entityDeltaEntity_t *ent = &table->entities[i];

		if ( ent->baselinePresent ) {
			ent->currentPresent = qfalse;
			ent->currentNumber = -1;
		}
	}
}

qboolean ED_TableSetBaselineEntity( entityDeltaTable_t *table, const entityState_t *state ) {
	entityDeltaEntity_t *ent;
	int i;

	if ( !table || !state || !ED_ValidEntityNumber( state->number ) ||
		entityStateFieldCount > ENTITY_DELTA_MAX_FIELDS ) {
		return qfalse;
	}

	ent = &table->entities[state->number];
	ent->baselinePresent = qtrue;
	ent->currentPresent = qfalse;
	ent->baselineNumber = state->number;
	ent->currentNumber = state->number;

	for ( i = 0; i < entityStateFieldCount; i++ ) {
		int *value = (int *)( (byte *)state + entityStateFields[i].offset );

		ent->fields[i].baselineValid = qtrue;
		ent->fields[i].baselineValue = *value;
		ent->fields[i].currentValue = *value;
		ent->fields[i].dirty = qfalse;
	}

	return qtrue;
}

qboolean ED_TableTrackEntity( entityDeltaTable_t *table, const entityState_t *state ) {
	entityDeltaEntity_t *ent;
	int i;

	if ( !table || !state || !ED_ValidEntityNumber( state->number ) ||
		entityStateFieldCount > ENTITY_DELTA_MAX_FIELDS ) {
		return qfalse;
	}

	ent = &table->entities[state->number];
	ent->currentPresent = qtrue;
	ent->currentNumber = state->number;

	for ( i = 0; i < entityStateFieldCount; i++ ) {
		int *value = (int *)( (byte *)state + entityStateFields[i].offset );

		ent->fields[i].currentValue = *value;
		if ( !ent->baselinePresent || !ent->fields[i].baselineValid ) {
			ent->fields[i].dirty = qtrue;
		} else {
			ent->fields[i].dirty = *value != ent->fields[i].baselineValue ? qtrue : qfalse;
		}
	}

	return qtrue;
}

void ED_TableFinishFrame( entityDeltaTable_t *table ) {
	int i;

	for ( i = 0; i < MAX_GENTITIES; i++ ) {
		entityDeltaEntity_t *ent = &table->entities[i];

		if ( ent->baselinePresent && !ent->currentPresent ) {
			ent->currentNumber = ent->baselineNumber;
		}
	}
}

void ED_TableCommit( entityDeltaTable_t *table ) {
	int i, field;

	for ( i = 0; i < MAX_GENTITIES; i++ ) {
		entityDeltaEntity_t *ent = &table->entities[i];

		if ( !ent->currentPresent ) {
			memset( ent, 0, sizeof( *ent ) );
			continue;
		}

		ent->baselinePresent = qtrue;
		ent->baselineNumber = ent->currentNumber;
		for ( field = 0; field < entityStateFieldCount; field++ ) {
			ent->fields[field].baselineValid = qtrue;
			ent->fields[field].baselineValue = ent->fields[field].currentValue;
			ent->fields[field].dirty = qfalse;
		}
	}
}

void ED_TableLoseBaseline( entityDeltaTable_t *table ) {
	ED_TableClear( table );
}

qboolean ED_BuildChangeset( const entityDeltaTable_t *table, entityDeltaChangeset_t *changeset ) {
	int entityNumber, field, numRecords;
	entityDeltaRecord_t *record;

	if ( !table || !changeset || entityStateFieldCount > ENTITY_DELTA_MAX_FIELDS ) {
		return qfalse;
	}

	memset( changeset, 0, sizeof( *changeset ) );
	changeset->version = 1;
	changeset->valid = qtrue;
	numRecords = 0;

	for ( entityNumber = 0; entityNumber < MAX_GENTITIES; entityNumber++ ) {
		const entityDeltaEntity_t *ent = &table->entities[entityNumber];
		qboolean baseline = ent->baselinePresent;
		qboolean current = ent->currentPresent;

		if ( !baseline && !current ) {
			continue;
		}
		if ( numRecords >= MAX_GENTITIES ) {
			return qfalse;
		}

		record = &changeset->records[numRecords];
		record->entityNumber = entityNumber;
		record->numFields = 0;

		if ( baseline && !current ) {
			record->op = ENTITY_DELTA_REMOVE;
			numRecords++;
			continue;
		}

		if ( !baseline && current ) {
			record->op = ENTITY_DELTA_ADD;
			for ( field = 0; field < entityStateFieldCount; field++ ) {
				record->fieldIndex[field] = (byte)field;
				record->fieldValue[field] = ent->fields[field].currentValue;
			}
			record->numFields = entityStateFieldCount;
			numRecords++;
			continue;
		}

		record->op = ENTITY_DELTA_UPDATE;
		for ( field = 0; field < entityStateFieldCount; field++ ) {
			if ( !ent->fields[field].dirty ) {
				continue;
			}

			if ( record->numFields >= ENTITY_DELTA_MAX_FIELDS ) {
				return qfalse;
			}
			record->fieldIndex[record->numFields] = (byte)field;
			record->fieldValue[record->numFields] = ent->fields[field].currentValue;
			record->numFields++;
		}

		if ( record->numFields ) {
			numRecords++;
		}
	}

	changeset->numRecords = numRecords;
	return qtrue;
}

qboolean ED_ValidateChangeset( const entityDeltaChangeset_t *changeset ) {
	int i, field;
	int lastEntity = -1;

	if ( !changeset || entityStateFieldCount > ENTITY_DELTA_MAX_FIELDS ||
		changeset->numRecords < 0 ||
		changeset->numRecords > MAX_GENTITIES || changeset->version != 1 ) {
		return qfalse;
	}

	for ( i = 0; i < changeset->numRecords; i++ ) {
		const entityDeltaRecord_t *record = &changeset->records[i];

		if ( !ED_ValidEntityNumber( record->entityNumber ) ||
			record->entityNumber <= lastEntity ) {
			return qfalse;
		}

		switch ( record->op ) {
		case ENTITY_DELTA_REMOVE:
			if ( record->numFields != 0 ) {
				return qfalse;
			}
			break;
		case ENTITY_DELTA_ADD:
			if ( record->numFields != entityStateFieldCount ) {
				return qfalse;
			}
			for ( field = 0; field < entityStateFieldCount; field++ ) {
				if ( record->fieldIndex[field] != field ) {
					return qfalse;
				}
			}
			break;
		case ENTITY_DELTA_UPDATE:
			if ( record->numFields < 1 || record->numFields > entityStateFieldCount ) {
				return qfalse;
			}
			for ( field = 0; field < record->numFields; field++ ) {
				if ( record->fieldIndex[field] >= entityStateFieldCount ) {
					return qfalse;
				}
				if ( field && record->fieldIndex[field] <= record->fieldIndex[field - 1] ) {
					return qfalse;
				}
			}
			break;
		default:
			return qfalse;
		}

		lastEntity = record->entityNumber;
	}

	return qtrue;
}

qboolean ED_ApplyEntityChange( const entityDeltaRecord_t *record, entityState_t *state ) {
	int i;

	if ( !record || !state || !ED_ValidEntityNumber( record->entityNumber ) ) {
		return qfalse;
	}

	if ( record->op == ENTITY_DELTA_REMOVE ) {
		memset( state, 0, sizeof( *state ) );
		state->number = MAX_GENTITIES - 1;
		return qtrue;
	}

	if ( record->op == ENTITY_DELTA_ADD ) {
		memset( state, 0, sizeof( *state ) );
	}

	state->number = record->entityNumber;

	for ( i = 0; i < record->numFields; i++ ) {
		int fieldIndex = record->fieldIndex[i];
		int *value;

		if ( fieldIndex < 0 || fieldIndex >= entityStateFieldCount ) {
			return qfalse;
		}

		value = (int *)( (byte *)state + entityStateFields[fieldIndex].offset );
		*value = record->fieldValue[i];
	}

	return qtrue;
}
