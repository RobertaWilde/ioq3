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

#include "q_shared.h"
#include "qcommon.h"

#define ED_CHANGESET_VERSION	1
#define ED_CHANGESET_COUNT_BITS	11
#define ED_CHANGESET_OP_BITS	2
#define ED_CHANGESET_INDEX_BITS	6

#define ED_FLOAT_INT_BITS		13
#define ED_FLOAT_INT_BIAS		(1 << ( ED_FLOAT_INT_BITS - 1 ))

static uint32_t ED_HashU32( uint32_t hash, uint32_t value ) {
	int i;

	for ( i = 0; i < 4; i++ ) {
		hash ^= ( value >> ( i * 8 ) ) & 0xff;
		hash *= 16777619u;
	}

	return hash;
}

static int ED_CanonicalFieldValue( const netField_t *field, int value ) {
	if ( field->bits == 0 ) {
		if ( *(float *)&value == 0.0f ) {
			return 0;
		}
	} else if ( field->bits < 32 ) {
		uint32_t mask = ( 1u << field->bits ) - 1u;
		value &= (int)mask;
	}

	return value;
}

static uint32_t ED_HashChangeset( const entityDeltaChangeset_t *changeset ) {
	uint32_t hash;
	int i, field;

	hash = 2166136261u;
	hash = ED_HashU32( hash, (uint32_t)changeset->version );
	hash = ED_HashU32( hash, (uint32_t)changeset->numRecords );

	for ( i = 0; i < changeset->numRecords; i++ ) {
		const entityDeltaRecord_t *record = &changeset->records[i];

		hash = ED_HashU32( hash, (uint32_t)record->entityNumber );
		hash = ED_HashU32( hash, (uint32_t)record->op );
		hash = ED_HashU32( hash, (uint32_t)record->numFields );

		for ( field = 0; field < record->numFields; field++ ) {
			hash = ED_HashU32( hash, (uint32_t)record->fieldIndex[field] );
			hash = ED_HashU32( hash, (uint32_t)ED_CanonicalFieldValue(
				&entityStateFields[record->fieldIndex[field]],
				record->fieldValue[field] ) );
		}
	}

	return hash;
}

static void ED_WriteFieldValue( msg_t *msg, const netField_t *field, int value ) {
	if ( field->bits == 0 ) {
		float fullFloat = *(float *)&value;
		int trunc = (int)fullFloat;

		if ( fullFloat == 0.0f ) {
			MSG_WriteBits( msg, 0, 1 );
		} else {
			MSG_WriteBits( msg, 1, 1 );
			if ( trunc == fullFloat && trunc + ED_FLOAT_INT_BIAS >= 0 &&
				trunc + ED_FLOAT_INT_BIAS < ( 1 << ED_FLOAT_INT_BITS ) ) {
				MSG_WriteBits( msg, 0, 1 );
				MSG_WriteBits( msg, trunc + ED_FLOAT_INT_BIAS, ED_FLOAT_INT_BITS );
			} else {
				MSG_WriteBits( msg, 1, 1 );
				MSG_WriteBits( msg, value, 32 );
			}
		}
	} else {
		if ( value == 0 ) {
			MSG_WriteBits( msg, 0, 1 );
		} else {
			MSG_WriteBits( msg, 1, 1 );
			MSG_WriteBits( msg, value, field->bits );
		}
	}
}

static qboolean ED_ReadFieldValue( msg_t *msg, const netField_t *field, int *value ) {
	int trunc;

	if ( field->bits == 0 ) {
		if ( MSG_ReadBits( msg, 1 ) == 0 ) {
			*value = 0;
		} else if ( MSG_ReadBits( msg, 1 ) == 0 ) {
			trunc = MSG_ReadBits( msg, ED_FLOAT_INT_BITS );
			trunc -= ED_FLOAT_INT_BIAS;
			*(float *)value = (float)trunc;
		} else {
			*value = MSG_ReadBits( msg, 32 );
		}
	} else {
		if ( MSG_ReadBits( msg, 1 ) == 0 ) {
			*value = 0;
		} else {
			*value = MSG_ReadBits( msg, field->bits );
		}
	}

	return msg->readcount > msg->cursize ? qfalse : qtrue;
}

void ED_WriteChangeset( msg_t *msg, const entityDeltaChangeset_t *changeset ) {
	int i, field;

	if ( !msg || !changeset || !ED_ValidateChangeset( changeset ) ) {
		if ( msg ) {
			msg->overflowed = qtrue;
		}
		return;
	}

	MSG_WriteBits( msg, ED_CHANGESET_VERSION, 8 );
	MSG_WriteBits( msg, changeset->numRecords, ED_CHANGESET_COUNT_BITS );

	for ( i = 0; i < changeset->numRecords; i++ ) {
		const entityDeltaRecord_t *record = &changeset->records[i];

		MSG_WriteBits( msg, record->entityNumber, GENTITYNUM_BITS );
		MSG_WriteBits( msg, record->op, ED_CHANGESET_OP_BITS );

		if ( record->op == ENTITY_DELTA_UPDATE ) {
			MSG_WriteBits( msg, record->numFields, ED_CHANGESET_INDEX_BITS );
		}

		if ( record->op == ENTITY_DELTA_REMOVE ) {
			continue;
		}

		for ( field = 0; field < record->numFields; field++ ) {
			if ( record->op == ENTITY_DELTA_UPDATE ) {
				MSG_WriteBits( msg, record->fieldIndex[field], ED_CHANGESET_INDEX_BITS );
			}
			ED_WriteFieldValue( msg, &entityStateFields[record->fieldIndex[field]],
				record->fieldValue[field] );
		}
	}

	MSG_WriteBits( msg, (int)ED_HashChangeset( changeset ), 32 );
}

qboolean ED_ReadChangeset( msg_t *msg, entityDeltaChangeset_t *changeset ) {
	int i, field, count;
	uint32_t checksum;

	if ( !msg || !changeset || entityStateFieldCount > ENTITY_DELTA_MAX_FIELDS ) {
		return qfalse;
	}

	memset( changeset, 0, sizeof( *changeset ) );
	changeset->version = MSG_ReadBits( msg, 8 );
	if ( changeset->version != ED_CHANGESET_VERSION ) {
		return qfalse;
	}

	count = MSG_ReadBits( msg, ED_CHANGESET_COUNT_BITS );
	if ( count < 0 || count > MAX_GENTITIES ) {
		return qfalse;
	}
	changeset->numRecords = count;

	for ( i = 0; i < count; i++ ) {
		entityDeltaRecord_t *record = &changeset->records[i];

		record->entityNumber = MSG_ReadBits( msg, GENTITYNUM_BITS );
		record->op = (entityDeltaOp_t)MSG_ReadBits( msg, ED_CHANGESET_OP_BITS );
		if ( record->entityNumber < 0 || record->entityNumber >= MAX_GENTITIES ) {
			return qfalse;
		}
		if ( record->op < ENTITY_DELTA_UPDATE || record->op > ENTITY_DELTA_REMOVE ) {
			return qfalse;
		}
		if ( i && record->entityNumber <= changeset->records[i - 1].entityNumber ) {
			return qfalse;
		}

		if ( record->op == ENTITY_DELTA_REMOVE ) {
			record->numFields = 0;
			continue;
		}

		if ( record->op == ENTITY_DELTA_ADD ) {
			record->numFields = entityStateFieldCount;
			for ( field = 0; field < record->numFields; field++ ) {
				record->fieldIndex[field] = (byte)field;
				if ( !ED_ReadFieldValue( msg, &entityStateFields[field],
					&record->fieldValue[field] ) ) {
					return qfalse;
				}
			}
			continue;
		}

		record->numFields = MSG_ReadBits( msg, ED_CHANGESET_INDEX_BITS );
		if ( record->numFields < 1 || record->numFields > entityStateFieldCount ) {
			return qfalse;
		}

		for ( field = 0; field < record->numFields; field++ ) {
			record->fieldIndex[field] = (byte)MSG_ReadBits( msg, ED_CHANGESET_INDEX_BITS );
			if ( record->fieldIndex[field] >= entityStateFieldCount ) {
				return qfalse;
			}
			if ( field && record->fieldIndex[field] <= record->fieldIndex[field - 1] ) {
				return qfalse;
			}
			if ( !ED_ReadFieldValue( msg, &entityStateFields[record->fieldIndex[field]],
				&record->fieldValue[field] ) ) {
				return qfalse;
			}
		}
	}

	if ( msg->readcount > msg->cursize ) {
		return qfalse;
	}

	checksum = (uint32_t)MSG_ReadBits( msg, 32 );
	if ( msg->readcount > msg->cursize || checksum != ED_HashChangeset( changeset ) ) {
		return qfalse;
	}

	changeset->checksum = checksum;
	changeset->valid = ED_ValidateChangeset( changeset );
	return changeset->valid;
}
