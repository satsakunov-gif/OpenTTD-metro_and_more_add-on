/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file object_sl.cpp Code handling saving and loading of objects */

#include "../stdafx.h"
#include "../object_base.h"
#include "../object_map.h"

#include "saveload.h"
#include "newgrf_sl.h"

#include "../safeguards.h"

static void Save_OBID()
{
	Save_NewGRFMapping(_object_mngr);
}

static void Load_OBID()
{
	Load_NewGRFMapping(_object_mngr);

	/* Metro mod: object types 5..8 are town services since metro_city v2, older NewGRF objects move up. */
	if (!SlXvIsFeaturePresent(XSLFI_METRO_CITY, 2)) {
		auto &mappings = _object_mngr.mappings;
		for (size_t i = mappings.size() - 1; i >= OBJECT_METRO_SCHOOL + METRO_OBJECT_COUNT; i--) mappings[i] = mappings[i - METRO_OBJECT_COUNT];
		for (size_t i = OBJECT_METRO_SCHOOL; i < OBJECT_METRO_SCHOOL + METRO_OBJECT_COUNT; i++) mappings[i] = {};
	}
	/* Metro mod: object types 9..14 are the power grid since metro_power v1, older NewGRF objects move up. */
	if (!SlXvIsFeaturePresent(XSLFI_METRO_POWER, 1)) {
		auto &mappings = _object_mngr.mappings;
		for (size_t i = mappings.size() - 1; i >= OBJECT_METRO_SUBSTATION + METRO_POWER_OBJECT_COUNT; i--) mappings[i] = mappings[i - METRO_POWER_OBJECT_COUNT];
		for (size_t i = OBJECT_METRO_SUBSTATION; i < OBJECT_METRO_SUBSTATION + METRO_POWER_OBJECT_COUNT; i++) mappings[i] = {};
	}
	/* Metro mod: object type 15 is the metro entrance since metro_underground v1, older NewGRF objects move up. */
	if (!SlXvIsFeaturePresent(XSLFI_METRO_UNDERGROUND, 1)) {
		auto &mappings = _object_mngr.mappings;
		for (size_t i = mappings.size() - 1; i >= OBJECT_METRO_ENTRANCE + METRO_UNDERGROUND_OBJECT_COUNT; i--) mappings[i] = mappings[i - METRO_UNDERGROUND_OBJECT_COUNT];
		mappings[OBJECT_METRO_ENTRANCE] = {};
	}
	/* Metro mod: object type 16 is the dam since metro_power v4, older NewGRF objects move up. */
	if (!SlXvIsFeaturePresent(XSLFI_METRO_POWER, 4)) {
		auto &mappings = _object_mngr.mappings;
		for (size_t i = mappings.size() - 1; i >= OBJECT_METRO_HYDRO_DAM + METRO_HYDRO_OBJECT_COUNT; i--) mappings[i] = mappings[i - METRO_HYDRO_OBJECT_COUNT];
		mappings[OBJECT_METRO_HYDRO_DAM] = {};
	}
}

static const ChunkHandler object_chunk_handlers[] = {
	{ 'OBID', Save_OBID, Load_OBID, nullptr,   nullptr, ChunkType::Table },
	MakeUpstreamChunkHandler<'OBJS', GeneralUpstreamChunkLoadInfo>(),
};

extern const ChunkHandlerTable _object_chunk_handlers(object_chunk_handlers);
