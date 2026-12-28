/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file object_land.h Sprites to use and how to display them for object tiles. */

#include "table/strings.h"

#define TILE_SEQ_LINE(sz, img) { 0, 0, 0, 16, 16, sz, {img, PAL_NONE} },

static const DrawTileSeqStruct _object_transmitter_seq[] = {
	{   7,  7,  0,  2,  2, 70, {SPR_TRANSMITTER, PAL_NONE}},
};

static const DrawTileSeqStruct _object_lighthouse_seq[] = {
	{   4,  4,  0,  7,  7, 61, {SPR_LIGHTHOUSE, PAL_NONE}},
};

static const DrawTileSeqStruct _object_statue_seq[] = {
	{   0,  0,  0, 16, 16, 25, {SPR_STATUE_COMPANY | (1 << PALETTE_MODIFIER_COLOUR), PAL_NONE}},
};

static const DrawTileSeqStruct _object_owned_land_seq[] = {
	{   8,  8,  0,  1,  1,  6, {SPR_BOUGHT_LAND    | (1 << PALETTE_MODIFIER_COLOUR), PAL_NONE}},
};

/* Metro mod services, temporarily drawn with vanilla house sprites (flats, hotel, office block, town houses). */
static const DrawTileSeqStruct _object_metro_school_seq[] = {
	{   0,  0,  0, 16, 16, 22, {0x5f3, PAL_NONE}},
};

static const DrawTileSeqStruct _object_metro_hospital_seq[] = {
	{   0,  0,  0, 16, 16, 45, {0x5aa, PALETTE_TO_STRUCT_WHITE}},
};

static const DrawTileSeqStruct _object_metro_university_seq[] = {
	{   0,  0,  0, 16, 16, 42, {0x5b4, PAL_NONE}},
};

/* Metro mod power grid, temporarily drawn with vanilla power station and transmitter sprites. */
static const DrawTileSeqStruct _object_metro_substation_seq[] = {
	{   1,  0,  0, 14, 15, 21, {0x805, PALETTE_TO_GREY}},
};

static const DrawTileSeqStruct _object_metro_gas_plant_seq[] = {
	{   0,  2,  0, 16, 12, 50, {0x802, PALETTE_TO_STRUCT_YELLOW}},
};

static const DrawTileSeqStruct _object_metro_nuclear_plant_seq[] = {
	{   1,  1,  0, 14, 14, 44, {0x7ff, PALETTE_TO_STRUCT_WHITE}},
};

static const DrawTileSeqStruct _object_metro_solar_plant_seq[] = {
	{   1,  0,  0, 14, 15,  5, {0x803, PALETTE_TO_STRUCT_BLUE}},
};

static const DrawTileSeqStruct _object_metro_wind_plant_seq[] = {
	{   7,  7,  0,  2,  2, 70, {SPR_TRANSMITTER, PALETTE_TO_STRUCT_WHITE}},
};

static const DrawTileSeqStruct _object_metro_vent_shaft_seq[] = {
	{   1,  1,  0, 14, 14, 12, {0x813, PALETTE_TO_STRUCT_CONCRETE}},
};

/* Metro mod entrance pavilion, temporarily a vanilla structure recoloured blue. */
static const DrawTileSeqStruct _object_metro_entrance_seq[] = {
	{   3,  3,  0, 10, 10,  8, {0x813, PALETTE_TO_STRUCT_BLUE}},
};

/* Metro mod dam, without the own sprites a grey hall. */
static const DrawTileSeqStruct _object_metro_hydro_dam_seq[] = {
	{   1,  0,  0, 14, 15, 21, {0x805, PALETTE_TO_STRUCT_CONCRETE}},
};

extern const DrawTileSpriteSpan _objects[] = {
	{ { SPR_FLAT_2_THIRD_GRASS_TILE, PAL_NONE }, _object_transmitter_seq },
	{ { SPR_FLAT_2_THIRD_GRASS_TILE, PAL_NONE }, _object_lighthouse_seq  },
	{ { SPR_CONCRETE_GROUND,         PAL_NONE }, _object_statue_seq      },
	{ { SPR_FLAT_BARE_LAND,          PAL_NONE }, _object_owned_land_seq  },
	{ { SPR_FLAT_BARE_LAND,          PAL_NONE } }, // OBJECT_HQ, drawn from _object_hq
	{ { 0x5f2,                       PAL_NONE }, _object_metro_school_seq       },
	{ { SPR_CONCRETE_GROUND,         PAL_NONE }, _object_metro_hospital_seq     },
	{ { SPR_CONCRETE_GROUND,         PAL_NONE }, _object_metro_university_seq   },
	{ { SPR_FLAT_GRASS_TILE,         PAL_NONE }, _object_transmitter_seq         }, // OBJECT_METRO_LANDMARK, own sprites by view
	{ { SPR_CONCRETE_GROUND,         PAL_NONE }, _object_metro_substation_seq    },
	{ { 0xf54,                       PAL_NONE }, _object_metro_gas_plant_seq     },
	{ { 0xf54,                       PAL_NONE }, _object_metro_nuclear_plant_seq },
	{ { SPR_CONCRETE_GROUND,         PAL_NONE }, _object_metro_solar_plant_seq   },
	{ { SPR_FLAT_GRASS_TILE,         PAL_NONE }, _object_metro_wind_plant_seq    },
	{ { SPR_CONCRETE_GROUND,         PAL_NONE }, _object_metro_vent_shaft_seq    },
	{ { SPR_CONCRETE_GROUND,         PAL_NONE }, _object_metro_entrance_seq      },
	{ { SPR_FLAT_WATER_TILE,         PAL_NONE }, _object_metro_hydro_dam_seq     }, // On the slope of the river, see DrawTile_Object.
};


static const DrawTileSeqStruct _object_hq_medium_north[] = {
	TILE_SEQ_LINE(20, SPR_MEDIUMHQ_NORTH_WALL | (1 << PALETTE_MODIFIER_COLOUR))
};

static const DrawTileSeqStruct _object_hq_medium_east[] = {
	TILE_SEQ_LINE(20, SPR_MEDIUMHQ_EAST_WALL  | (1 << PALETTE_MODIFIER_COLOUR))
};

static const DrawTileSeqStruct _object_hq_medium_west[] = {
	TILE_SEQ_LINE(20, SPR_MEDIUMHQ_WEST_WALL  | (1 << PALETTE_MODIFIER_COLOUR))
};

static const DrawTileSeqStruct _object_hq_large_north[] = {
	TILE_SEQ_LINE(50, SPR_LARGEHQ_NORTH_BUILD | (1 << PALETTE_MODIFIER_COLOUR))
};

static const DrawTileSeqStruct _object_hq_large_east[] = {
	TILE_SEQ_LINE(50, SPR_LARGEHQ_EAST_BUILD  | (1 << PALETTE_MODIFIER_COLOUR))
};

static const DrawTileSeqStruct _object_hq_large_west[] = {
	TILE_SEQ_LINE(50, SPR_LARGEHQ_WEST_BUILD  | (1 << PALETTE_MODIFIER_COLOUR))
};

static const DrawTileSeqStruct _object_hq_huge_north[] = {
	TILE_SEQ_LINE(60, SPR_HUGEHQ_NORTH_BUILD  | (1 << PALETTE_MODIFIER_COLOUR))
};

static const DrawTileSeqStruct _object_hq_huge_east[] = {
	TILE_SEQ_LINE(60, SPR_HUGEHQ_EAST_BUILD   | (1 << PALETTE_MODIFIER_COLOUR))
};

static const DrawTileSeqStruct _object_hq_huge_west[] = {
	TILE_SEQ_LINE(60, SPR_HUGEHQ_WEST_BUILD   | (1 << PALETTE_MODIFIER_COLOUR))
};

#undef TILE_SEQ_LINE

#define TILE_SPRITE_LINE(img, dtss) { {img | (1 << PALETTE_MODIFIER_COLOUR), PAL_NONE}, dtss },
#define TILE_SPRITE_LINE_NOTHING(img) { {img | (1 << PALETTE_MODIFIER_COLOUR), PAL_NONE} },

static const DrawTileSpriteSpan _object_hq[] = {
	TILE_SPRITE_LINE_NOTHING(SPR_TINYHQ_NORTH)
	TILE_SPRITE_LINE_NOTHING(SPR_TINYHQ_WEST)
	TILE_SPRITE_LINE_NOTHING(SPR_TINYHQ_EAST)
	TILE_SPRITE_LINE_NOTHING(SPR_TINYHQ_SOUTH)

	TILE_SPRITE_LINE_NOTHING(SPR_SMALLHQ_NORTH)
	TILE_SPRITE_LINE_NOTHING(SPR_SMALLHQ_WEST)
	TILE_SPRITE_LINE_NOTHING(SPR_SMALLHQ_EAST)
	TILE_SPRITE_LINE_NOTHING(SPR_SMALLHQ_SOUTH)

	TILE_SPRITE_LINE(SPR_MEDIUMHQ_NORTH,       _object_hq_medium_north)
	TILE_SPRITE_LINE(SPR_MEDIUMHQ_WEST,        _object_hq_medium_west)
	TILE_SPRITE_LINE(SPR_MEDIUMHQ_EAST,        _object_hq_medium_east)
	TILE_SPRITE_LINE_NOTHING(SPR_MEDIUMHQ_SOUTH)

	TILE_SPRITE_LINE(SPR_LARGEHQ_NORTH_GROUND, _object_hq_large_north)
	TILE_SPRITE_LINE(SPR_LARGEHQ_WEST_GROUND,  _object_hq_large_west)
	TILE_SPRITE_LINE(SPR_LARGEHQ_EAST_GROUND,  _object_hq_large_east)
	TILE_SPRITE_LINE_NOTHING(SPR_LARGEHQ_SOUTH)

	TILE_SPRITE_LINE(SPR_HUGEHQ_NORTH_GROUND,  _object_hq_huge_north)
	TILE_SPRITE_LINE(SPR_HUGEHQ_WEST_GROUND,   _object_hq_huge_west)
	TILE_SPRITE_LINE(SPR_HUGEHQ_EAST_GROUND,   _object_hq_huge_east)
	TILE_SPRITE_LINE_NOTHING(SPR_HUGEHQ_SOUTH)
};

#undef TILE_SPRITE_LINE
#undef TILE_SPRITE_LINE_NOTHING

#define M(name, size, build_cost_multiplier, clear_cost_multiplier, height, introduction_date, climate, gen_amount, flags, ctrl_flags) { {ObjectClassID::Invalid(), 0}, StandardGRFFileProps{}, AnimationInfo<ObjectAnimationTriggers>{}, name, climate, size, build_cost_multiplier, clear_cost_multiplier, CalTime::Date{}, CalTime::MAX_DATE + 1, flags, ctrl_flags, {0, 0, 0, 0}, ObjectCallbackMasks{}, height, 1, gen_amount, OVMT_DEFAULT, 0, {} }

/** Climate temperate. */
#define T LandscapeType::Temperate
/** Climate sub-arctic. */
#define A LandscapeType::Arctic
/** Climate sub-tropic. */
#define S LandscapeType::Tropic
/** Climate toyland. */
#define Y LandscapeType::Toyland
/** Specification of the original object structures. */
extern const ObjectSpec _original_objects[] = {
	M(STR_LAI_OBJECT_DESCRIPTION_TRANSMITTER,          0x11,   0,   0, 10, CalTime::DateAtStartOfYear(CalTime::ORIGINAL_BASE_YEAR), LandscapeTypes({T,A,S  }), 15, ObjectFlags({ObjectFlag::CannotRemove, ObjectFlag::OnlyInScenedit}), ObjectCtrlFlags{}),
	M(STR_LAI_OBJECT_DESCRIPTION_LIGHTHOUSE,           0x11,   0,   0,  8, CalTime::Date{}, LandscapeTypes({T,A    }),  8, ObjectFlags({ObjectFlag::CannotRemove, ObjectFlag::OnlyInScenedit, ObjectFlag::ScaleByWater}), ObjectCtrlFlags{}),
	M(STR_TOWN_BUILDING_NAME_STATUE_1,                 0x11,   0,   0,  5, CalTime::Date{}, LandscapeTypes({T,S,A,Y}),  0, ObjectFlags({ObjectFlag::CannotRemove, ObjectFlag::OnlyInGame, ObjectFlag::OnlyInScenedit}), ObjectCtrlFlags{}), // Yes, we disallow building this everywhere. Happens in "special" case!
	M(STR_LAI_OBJECT_DESCRIPTION_COMPANY_OWNED_LAND,   0x11,  10,  10,  0, CalTime::Date{}, LandscapeTypes({T,S,A,Y}),  0, ObjectFlags({ObjectFlag::Autoremove, ObjectFlag::OnlyInGame, ObjectFlag::ClearIncome, ObjectFlag::HasNoFoundation}), ObjectCtrlFlags({ObjectCtrlFlag::UseLandGround})), // Only non-silly use case is to use it when you cannot build a station, so disallow bridges
	M(STR_LAI_OBJECT_DESCRIPTION_COMPANY_HEADQUARTERS, 0x22,   0,   0,  7, CalTime::Date{}, LandscapeTypes({T,S,A,Y}),  0, ObjectFlags({ObjectFlag::CannotRemove, ObjectFlag::OnlyInGame}), ObjectCtrlFlags{}),
	/* Metro mod services: built only by CmdMetroBuildService, which computes the cost itself. */
	M(STR_METRO_SERVICE_SCHOOL,                        0x11,   0,  20,  3, CalTime::Date{}, LandscapeTypes({T,S,A,Y}),  0, ObjectFlags({ObjectFlag::OnlyInGame}), ObjectCtrlFlags{}),
	M(STR_METRO_SERVICE_HOSPITAL,                      0x11,   0,  20,  6, CalTime::Date{}, LandscapeTypes({T,S,A,Y}),  0, ObjectFlags({ObjectFlag::OnlyInGame}), ObjectCtrlFlags{}),
	M(STR_METRO_SERVICE_UNIVERSITY,                    0x11,   0,  20,  6, CalTime::Date{}, LandscapeTypes({T,S,A,Y}),  0, ObjectFlags({ObjectFlag::OnlyInGame}), ObjectCtrlFlags{}),
	/* Metro mod landmark (museum, TV tower, park by view); the slot was the fire station once. Built by CmdMetroBuildService too. */
	M(STR_METRO_OBJECT_LANDMARK,                       0x11,   0,  20,  6, CalTime::Date{}, LandscapeTypes({T,S,A,Y}),  0, ObjectFlags({ObjectFlag::OnlyInGame}), ObjectCtrlFlags{}),
	/* Metro mod power grid: built only by CmdMetroBuildPowerObject, which computes the cost itself. */
	M(STR_METRO_POWER_SUBSTATION,                      0x11,   0,  20,  3, CalTime::Date{}, LandscapeTypes({T,S,A,Y}),  0, ObjectFlags({ObjectFlag::OnlyInGame}), ObjectCtrlFlags{}),
	M(STR_METRO_POWER_GAS,                             0x22,   0,  20,  7, CalTime::Date{}, LandscapeTypes({T,S,A,Y}),  0, ObjectFlags({ObjectFlag::OnlyInGame}), ObjectCtrlFlags{}),
	M(STR_METRO_POWER_NUCLEAR,                         0x22,   0,  40,  6, CalTime::Date{}, LandscapeTypes({T,S,A,Y}),  0, ObjectFlags({ObjectFlag::OnlyInGame}), ObjectCtrlFlags{}),
	M(STR_METRO_POWER_SOLAR,                           0x22,   0,  10,  1, CalTime::Date{}, LandscapeTypes({T,S,A,Y}),  0, ObjectFlags({ObjectFlag::OnlyInGame}), ObjectCtrlFlags{}),
	M(STR_METRO_POWER_WIND,                            0x11,   0,  10,  9, CalTime::Date{}, LandscapeTypes({T,S,A,Y}),  0, ObjectFlags({ObjectFlag::OnlyInGame}), ObjectCtrlFlags{}),
	M(STR_METRO_POWER_VENT,                            0x11,   0,  20,  2, CalTime::Date{}, LandscapeTypes({T,S,A,Y}),  0, ObjectFlags({ObjectFlag::OnlyInGame}), ObjectCtrlFlags{}),
	/* Metro mod underground: built only by CmdMetroBuildEntrance. */
	M(STR_METRO_UNDERGROUND_ENTRANCE,                   0x11,   0,  20,  1, CalTime::Date{}, LandscapeTypes({T,S,A,Y}),  0, ObjectFlags({ObjectFlag::OnlyInGame}), ObjectCtrlFlags{}),
	/* Metro mod dam: built only by CmdMetroBuildPowerObject on a sloped river tile. */
	M(STR_METRO_POWER_HYDRO,                            0x11,   0,  30,  2, CalTime::Date{}, LandscapeTypes({T,S,A,Y}),  0, ObjectFlags({ObjectFlag::OnlyInGame, ObjectFlag::BuiltOnWater, ObjectFlag::HasNoFoundation}), ObjectCtrlFlags{}),
};

#undef M
#undef Y
#undef S
#undef A
#undef T
