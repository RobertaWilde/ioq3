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

#ifndef _ENTITY_DELTA_H_
#define _ENTITY_DELTA_H_

#include "q_shared.h"

#define ENTITY_DELTA_MAX_FIELDS		64
#define ENTITY_DELTA_MAX_ENTITIES	MAX_GENTITIES

struct msg_s;

typedef struct {
	char	*name;
	int		offset;
	int		bits;		// 0 = float
} netField_t;

extern netField_t entityStateFields[];
extern const int entityStateFieldCount;

/*
entityDeltaField_t is the "entity -> field" part of the baseline table.
baselineValue is the last committed value, currentValue is the value seen
while the current frame is being assembled, and dirty is the field-level
change flag.
*/
typedef struct {
	qboolean	baselineValid;
	qboolean	dirty;
	int			baselineValue;
	int			currentValue;
} entityDeltaField_t;

typedef struct {
	qboolean			baselinePresent;
	qboolean			currentPresent;
	int					baselineNumber;
	int					currentNumber;
	entityDeltaField_t	fields[ENTITY_DELTA_MAX_FIELDS];
} entityDeltaEntity_t;

typedef struct {
	entityDeltaEntity_t	entities[ENTITY_DELTA_MAX_ENTITIES];
} entityDeltaTable_t;

typedef enum {
	ENTITY_DELTA_UPDATE = 0,
	ENTITY_DELTA_ADD = 1,
	ENTITY_DELTA_REMOVE = 2
} entityDeltaOp_t;

typedef struct {
	int					entityNumber;
	entityDeltaOp_t		op;
	int					numFields;
	byte				fieldIndex[ENTITY_DELTA_MAX_FIELDS];
	int					fieldValue[ENTITY_DELTA_MAX_FIELDS];
} entityDeltaRecord_t;

typedef struct {
	qboolean			valid;
	int					numRecords;
	int					version;
	uint32_t			checksum;
	entityDeltaRecord_t	records[ENTITY_DELTA_MAX_ENTITIES];
} entityDeltaChangeset_t;

void ED_TableClear( entityDeltaTable_t *table );
void ED_TableStartFrame( entityDeltaTable_t *table );
qboolean ED_TableSetBaselineEntity( entityDeltaTable_t *table, const entityState_t *state );
qboolean ED_TableTrackEntity( entityDeltaTable_t *table, const entityState_t *state );
void ED_TableFinishFrame( entityDeltaTable_t *table );
void ED_TableCommit( entityDeltaTable_t *table );
void ED_TableLoseBaseline( entityDeltaTable_t *table );

qboolean ED_BuildChangeset( const entityDeltaTable_t *table, entityDeltaChangeset_t *changeset );
qboolean ED_ValidateChangeset( const entityDeltaChangeset_t *changeset );
qboolean ED_ApplyEntityChange( const entityDeltaRecord_t *record, entityState_t *state );

void ED_WriteChangeset( struct msg_s *msg, const entityDeltaChangeset_t *changeset );
qboolean ED_ReadChangeset( struct msg_s *msg, entityDeltaChangeset_t *changeset );

#endif // _ENTITY_DELTA_H_
