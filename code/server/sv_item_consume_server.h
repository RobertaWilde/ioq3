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

#ifndef __SV_ITEM_CONSUME_SERVER_H
#define __SV_ITEM_CONSUME_SERVER_H

#include "../qcommon/q_shared.h"

void SV_ItemConsume_ClientEnterWorld(int client_num);
void SV_ItemConsume_ClientDisconnect(int client_num);

int SV_ItemConsume_BeginClientUse(int client_num, int item_id, int quantity,
	int command_time);
void SV_ItemConsume_EndClientUse(int client_num, qboolean consumed);

#endif
