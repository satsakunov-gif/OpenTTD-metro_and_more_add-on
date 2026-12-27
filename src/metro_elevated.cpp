/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/**
 * @file metro_elevated.cpp Metro mod: elevated monorail.
 *
 * Monorail track and stations can be raised to level 2 or 3 above the ground (flat tiles only). Ramps (one level per
 * tile) join them to the ground; spans over houses, roads, rails and water are bridges between elevated bridge heads,
 * at most #METRO_ELEVATED_MAX_SPAN tiles long. Track at different heights never joins: every construction checks the
 * height where its track meets the neighbour's track (#MetroCheckTrackEdges).
 */

#include "stdafx.h"
#include "metro_elevated.h"
#include "metro_level_tools.h"
#include "metro_sprites.h"
#include "metro_elevated_cmd.h"
#include "metro_underground.h"
#include "bridge.h"
#include "bridge_map.h"
#include "command_func.h"
#include "company_base.h"
#include "company_func.h"
#include "console_func.h"
#include "console_type.h"
#include "date_func.h"
#include "economy_func.h"
#include "gfx_func.h"
#include "gui.h"
#include "house.h"
#include "landscape.h"
#include "rail.h"
#include "signal_func.h"
#include "slope_func.h"
#include "sprite.h"
#include "strings_func.h"
#include "tilehighlight_func.h"
#include "town.h"
#include "town_map.h"
#include "transparency.h"
#include "track_func.h"
#include "tunnelbridge_cmd.h"
#include "vehicle_func.h"
#include "viewport_func.h"
#include "window_func.h"
#include "window_gui.h"
#include "zoom_func.h"
#include "tile_cmd.h"
#include "engine_base.h"
#include "engine_func.h"
#include "rail_cmd.h"
#include "road_cmd.h"
#include "pathfinder/yapf/yapf_cache.h"
#include "waypoint_cmd.h"
#include "landscape_cmd.h"
#include "water_map.h"
#include "station_cmd.h"
#include "newgrf_station.h"
#include "tilearea_type.h"
#include "train.h"
#include "vehicle_cmd.h"
#include "tile_track_func.h"
#include "core/backup_type.hpp"
#include "core/string_consumer.hpp"
#include "widgets/rail_widget.h"
#include "table/metro_elevated_tables.h"
#include "table/sprites.h"
#include "table/strings.h"

#include "safeguards.h"

uint _metro_elevated_bridge_level = 0;
uint _metro_elevated_build_level = 0;

/* ---------------------------------------------------------------------------------------------- */
/* Height                                                                                         */
/* ---------------------------------------------------------------------------------------------- */

/** Pixel height of the track on an elevated plain rail tile at (x, y); @p ground_z is the height of the flat tile. */
int MetroElevatedTrackPixelZ(TileIndex tile, uint x, uint y, int ground_z)
{
	int z = ground_z + GetMetroElevation(tile) * TILE_HEIGHT;
	if (IsMetroRamp(tile)) z += GetPartialPixelZ(x & 0xF, y & 0xF, InclinedSlope(GetMetroRampUpDir(tile)));
	return z;
}

bool IsMetroElevatedRailType(RailType rt)
{
	return rt < RAILTYPE_END && GetRailTypeInfo(rt)->label == RAILTYPE_LABEL_MONO;
}

bool IsMetroElevatedAvailable(RailType railtype)
{
	return Company::IsValidID(_local_company) && IsMetroElevatedRailType(railtype) && HasRailTypeAvail(_local_company, railtype);
}

/* ---------------------------------------------------------------------------------------------- */
/* Joints between tiles                                                                           */
/* ---------------------------------------------------------------------------------------------- */

/** Rail track bits of @p tile that reach its edge @p dir (none on the bridge or tunnel side of a head). */
static TrackBits GetRailTrackBitsAtEdge(TileIndex tile, DiagDirection dir)
{
	if (!IsValidTile(tile)) return TRACK_BIT_NONE;
	if (IsTileType(tile, TileType::TunnelBridge)) {
		if (GetTunnelBridgeTransportType(tile) != TransportType::Rail || dir == GetTunnelBridgeDirection(tile)) return TRACK_BIT_NONE;
	}
	TrackBits bits = TrackdirBitsToTrackBits(GetTileTrackStatus(tile, TransportType::Rail, 0).trackdirs);
	return bits & DiagdirReachesTracks(ReverseDiagDir(dir));
}

/** Height of the track where it crosses the edge @p dir of @p tile. */
static int GetEdgePixelZ(TileIndex tile, DiagDirection dir)
{
	TileIndexDiffC d = TileIndexDiffCByDiagDir(dir);
	auto offset = [](int step) { return step > 0 ? static_cast<int>(TILE_SIZE) - 1 : (step < 0 ? 0 : static_cast<int>(TILE_SIZE) / 2); };
	return GetSlopePixelZ(TileX(tile) * TILE_SIZE + offset(d.x), TileY(tile) * TILE_SIZE + offset(d.y), true);
}

/** The heights of two joined tracks differ by less than a level. */
static bool SameHeight(int z1, int z2)
{
	return std::abs(z1 - z2) <= 2;
}

/**
 * Check that the track @p bits of @p tile meet the neighbouring track at the same height,
 * when the tile or its neighbour is elevated.
 */
CommandCost MetroCheckTrackEdges(TileIndex tile, TrackBits bits)
{
	for (DiagDirection dir : EnumRange(DiagDirection::End)) {
		if ((bits & DiagdirReachesTracks(ReverseDiagDir(dir))) == TRACK_BIT_NONE) continue;
		TileIndex next = TileAddByDiagDir(tile, dir);
		if (!IsValidTile(next)) continue;
		DiagDirection back = ReverseDiagDir(dir);
		if (GetRailTrackBitsAtEdge(next, back) == TRACK_BIT_NONE) continue;
		if (!IsMetroElevatedTile(tile) && !IsMetroElevatedTile(next)) continue;
		if (!SameHeight(GetEdgePixelZ(tile, dir), GetEdgePixelZ(next, back))) return CommandCost(STR_METRO_ELEVATED_ERR_HEIGHT);
	}
	return CommandCost();
}

/** Check that track ending at the edge @p dir of @p tile at height @p z meets the neighbour's track there at the same height. */
CommandCost MetroCheckEdgeAgainstZ(TileIndex tile, DiagDirection dir, int z)
{
	TileIndex next = TileAddByDiagDir(tile, dir);
	if (!IsValidTile(next)) return CommandCost();
	DiagDirection back = ReverseDiagDir(dir);
	if (GetRailTrackBitsAtEdge(next, back) == TRACK_BIT_NONE) return CommandCost();
	if (!SameHeight(GetEdgePixelZ(next, back), z)) return CommandCost(STR_METRO_ELEVATED_ERR_HEIGHT);
	return CommandCost();
}

/** A tile with elevated track cannot be changed this way. */
CommandCost MetroCheckNotElevated(TileIndex tile)
{
	if (IsMetroElevatedTile(tile)) return CommandCost(STR_METRO_ELEVATED_ERR_ELEVATED);
	return CommandCost();
}

/** A span at @p bridge_height (levels) may pass over the house on @p tile: not a high-rise, enough room. */
CommandCost MetroCheckBridgeAboveHouse(TileIndex tile, int bridge_height)
{
	HouseID house = GetHouseType(tile);
	GetHouseNorthPart(house);
	if (HouseSpec::Get(house)->population >= METRO_ELEVATED_TALL_HOUSE_POPULATION) return CommandCost(STR_METRO_ELEVATED_ERR_TALL_HOUSE);
	if (GetTileMaxZ(tile) + static_cast<int>(METRO_ELEVATED_HOUSE_CLEARANCE) > bridge_height) return CommandCost(STR_METRO_ELEVATED_ERR_LOW_OVER_HOUSE);
	return CommandCost();
}

/* ---------------------------------------------------------------------------------------------- */
/* Drawing                                                                                        */
/* ---------------------------------------------------------------------------------------------- */

/**
 * Draw the ground and the pillars under an elevated tile and lift the following ground sprites (the track) to the
 * elevated height, like a foundation does. Raises @p ti->z to the track.
 */
void MetroDrawElevatedBase(TileInfo *ti, uint level, Axis axis)
{
	static constexpr int BRIDGE_Z_START = 3;
	static constexpr int PILLAR_Z_OFFSET = TILE_HEIGHT - BRIDGE_Z_START;

	DrawGroundSprite(SPR_FLAT_GRASS_TILE, PAL_NONE);

	int deck = ti->z + static_cast<int>(level * TILE_HEIGHT);
	/* A pillar under every second tile of a straight line, and under every other piece. */
	const bool straight = IsPlainRailTile(ti->tile) && !IsMetroRamp(ti->tile) && (GetTrackBits(ti->tile) == TRACK_BIT_X || GetTrackBits(ti->tile) == TRACK_BIT_Y);
	const bool has_pillar = !straight || (TileX(ti->tile) + TileY(ti->tile)) % 2 == 0;
	if (has_pillar && !IsInvisibilitySet(TransparencyOption::Bridges)) {
		/* One pillar in the middle of the tile, under the beam. */
		SpriteID pillar = axis == Axis::X ? METRO_ELEVATED_PILLAR_X : METRO_ELEVATED_PILLAR_Y;
		uint8_t w = axis == Axis::X ? TILE_SIZE : 2;
		uint8_t h = axis == Axis::X ? 2 : TILE_SIZE;
		bool transparent = IsTransparencySet(TransparencyOption::Bridges);
		int x = ti->x + (axis == Axis::X ? 0 : METRO_ELEVATED_PILLAR_OFFSET);
		int y = ti->y + (axis == Axis::X ? METRO_ELEVATED_PILLAR_OFFSET : 0);
		if (MetroHasSprite(MetroSpriteId::Pillar)) {
			/* Own concrete pillar: the foot, storeys from the ground, the last one up to the head under the beam. */
			static constexpr SpriteBounds storey({7, 7, 0}, {2, 2, TILE_HEIGHT}, {-7, -7, 0});
			const int beam = deck + (IsMetroRamp(ti->tile) ? static_cast<int>(TILE_HEIGHT) / 2 : 0); // Height of the beam in the middle of the tile.
			const int top = beam - METRO_ELEVATED_HEAD_DROP - static_cast<int>(TILE_HEIGHT);
			AddSortableSpriteToDraw(MetroSprite(MetroSpriteId::Pillar, 0, 2), PAL_NONE, ti->x, ti->y, ti->z, SpriteBounds({7, 7, 0}, {2, 2, 1}, {-7, -7, 0}), transparent);
			for (int z = ti->z; z < top; z += TILE_HEIGHT) AddSortableSpriteToDraw(MetroSprite(MetroSpriteId::Pillar, 0, 0), PAL_NONE, ti->x, ti->y, z, storey, transparent);
			if (beam - METRO_ELEVATED_HEAD_DROP > ti->z + 2) AddSortableSpriteToDraw(MetroSprite(MetroSpriteId::Pillar, 0, 0), PAL_NONE, ti->x, ti->y, std::max(top, ti->z), storey, transparent);
			AddSortableSpriteToDraw(MetroSprite(MetroSpriteId::Pillar, 0, 1), PAL_NONE, ti->x, ti->y, beam, SpriteBounds({7, 7, -METRO_ELEVATED_HEAD_DROP}, {2, 2, 2}, {-7, -7, METRO_ELEVATED_HEAD_DROP}), transparent);
		} else for (int z = deck - BRIDGE_Z_START; z >= ti->z - BRIDGE_Z_START; z -= TILE_HEIGHT) {
			AddSortableSpriteToDraw(pillar, PAL_NONE, x, y, z, {{0, 0, -PILLAR_Z_OFFSET}, {w, h, BB_HEIGHT_UNDER_BRIDGE}, {0, 0, PILLAR_Z_OFFSET}}, transparent);
		}
	}

	/* The deck: the parent sprite of the track sprites drawn next. */
	AddSortableSpriteToDraw(SPR_EMPTY_BOUNDING_BOX, PAL_NONE, ti->x, ti->y, deck - static_cast<int>(TILE_HEIGHT), {{}, {TILE_SIZE, TILE_SIZE, TILE_HEIGHT - 1}, {}});
	OffsetGroundSprite(0, -static_cast<int>(TILE_HEIGHT));
	ti->z = deck;
}

/** Draw the beam of the elevated monorail: single rail pieces without ground (vanilla sprites for now). */
void MetroDrawElevatedPieces(const TileInfo *ti, RailType rt, TrackBits bits)
{
	const RailTypeInfo *rti = GetRailTypeInfo(rt);
	if (ti->tileh != SLOPE_FLAT) {
		/* A ramp: the sloped piece rising towards the slope. */
		DiagDirection up = DiagDirection::NE;
		switch (ti->tileh) {
			case SLOPE_NE: up = DiagDirection::NE; break;
			case SLOPE_SE: up = DiagDirection::SE; break;
			case SLOPE_SW: up = DiagDirection::SW; break;
			case SLOPE_NW: up = DiagDirection::NW; break;
			default: break;
		}
		DrawGroundSprite(MetroSprite(MetroSpriteId::Beam, rti->base_sprites.single_sloped + to_underlying(up), 6 + to_underlying(up)), PAL_NONE);
		return;
	}
	const SpriteID pieces[] = {
		rti->base_sprites.single_x, rti->base_sprites.single_y, rti->base_sprites.single_n,
		rti->base_sprites.single_s, rti->base_sprites.single_w, rti->base_sprites.single_e,
	};
	/* The single rail drawn in three layers makes a solid beam (no gaps between the sleepers). */
	for (Track t : SetTrackBitIterator(bits)) {
		if (MetroHasSprite(MetroSpriteId::Beam)) {
			DrawGroundSprite(MetroSprite(MetroSpriteId::Beam, 0, t), PAL_NONE);
			continue;
		}
		for (int dz = -METRO_ELEVATED_BEAM_THICKNESS + 1; dz <= 0; dz++) DrawGroundSpriteAt(pieces[t], PAL_NONE, 0, 0, dz);
	}
}

/** Draw an elevated plain rail tile or ramp: ground, pillar and beam. */
void MetroDrawElevatedTrack(TileInfo *ti, TrackBits rails)
{
	uint level = GetMetroElevation(ti->tile);
	Axis axis = (rails & TRACK_BIT_Y) != TRACK_BIT_NONE && (rails & TRACK_BIT_X) == TRACK_BIT_NONE ? Axis::Y : Axis::X;
	if (level != 0) {
		MetroDrawElevatedBase(ti, level, axis);
	} else {
		DrawGroundSprite(SPR_FLAT_GRASS_TILE, PAL_NONE); // Foot of a ramp.
	}
	if (IsMetroRamp(ti->tile)) ti->tileh = InclinedSlope(GetMetroRampUpDir(ti->tile));
	MetroDrawElevatedPieces(ti, GetRailType(ti->tile), rails);
}

/* ---------------------------------------------------------------------------------------------- */
/* Commands                                                                                       */
/* ---------------------------------------------------------------------------------------------- */

/** Rail track bits of a rail, station or bridge head tile. */
static TrackBits GetTileRailBits(TileIndex tile)
{
	return TrackdirBitsToTrackBits(GetTileTrackStatus(tile, TransportType::Rail, 0).trackdirs);
}

/** Common checks of a monorail tile of the current company that gets a new height. */
static CommandCost CheckElevatableTile(TileIndex tile)
{
	CommandCost ret = CheckTileOwnership(tile);
	if (ret.Failed()) return ret;
	if (!IsMetroElevatedRailType(GetRailType(tile))) return CommandCost(STR_METRO_ELEVATED_ERR_NOT_MONORAIL);
	if (GetTileSlope(tile) != SLOPE_FLAT) return CommandCost(STR_METRO_ELEVATED_ERR_FLAT);
	if (IsBridgeAbove(tile)) return CommandCost(STR_ERROR_MUST_DEMOLISH_BRIDGE_FIRST);
	return EnsureNoVehicleOnGround(tile);
}

/** Saved height of a tile, to undo a trial change. */
struct ElevationBackup {
	TileIndex tile;
	uint level;
	bool ramp;
	DiagDirection up;
};

static void RestoreElevations(const std::vector<ElevationBackup> &backup)
{
	for (const ElevationBackup &b : backup) {
		SetMetroElevation(b.tile, b.level);
		if (IsPlainRailTile(b.tile)) SetMetroRamp(b.tile, b.ramp, b.up);
	}
}

static ElevationBackup BackupElevation(TileIndex tile)
{
	bool ramp = IsMetroRamp(tile);
	return {tile, GetMetroElevation(tile), ramp, ramp ? GetMetroRampUpDir(tile) : DiagDirection::SW};
}

/** After a trial change of the tiles: check their joints, then keep (execute) or undo the change. */
static CommandCost FinishElevationChange(DoCommandFlags flags, const std::vector<ElevationBackup> &backup, CommandCost cost)
{
	for (const ElevationBackup &b : backup) {
		CommandCost ret = MetroCheckTrackEdges(b.tile, GetTileRailBits(b.tile));
		if (ret.Failed()) {
			RestoreElevations(backup);
			return ret;
		}
	}
	if (!flags.Test(DoCommandFlag::Execute)) {
		RestoreElevations(backup);
		return cost;
	}
	for (const ElevationBackup &b : backup) MarkTileDirtyByTile(b.tile, VMDF_NONE, METRO_ELEVATED_MAX_LEVEL + 1);
	return cost;
}

/**
 * Raise monorail track and stations of a rectangle to @p level, or lower them to the ground (level 0, also ramps).
 * @param flags type of operation
 * @param tile one corner of the rectangle
 * @param start other corner
 * @param level 0, or #METRO_ELEVATED_MIN_LEVEL .. #METRO_ELEVATED_MAX_LEVEL
 */
CommandCost CmdMetroElevateRail(DoCommandFlags flags, TileIndex tile, TileIndex start, uint8_t level)
{
	if (!Company::IsValidID(_current_company)) return CMD_ERROR;
	if (start >= Map::Size() || level > METRO_ELEVATED_MAX_LEVEL || (level != 0 && level < METRO_ELEVATED_MIN_LEVEL)) return CMD_ERROR;

	CommandCost cost(ExpensesType::Construction);
	CommandCost last_error(STR_METRO_ELEVATED_ERR_NO_TRACK);
	std::vector<ElevationBackup> backup;
	for (TileIndex t : TileArea(start, tile)) {
		bool rail = IsPlainRailTile(t);
		if (!rail && !HasStationTileRail(t) && !IsRailDepotTile(t)) continue;
		if (GetMetroElevation(t) == level && !IsMetroRamp(t)) continue;
		if (level != 0 && IsMetroRamp(t)) {
			last_error = CommandCost(STR_METRO_ELEVATED_ERR_RAMP_HERE);
			continue;
		}
		CommandCost ret = CheckElevatableTile(t);
		if (ret.Failed()) {
			last_error = ret;
			continue;
		}
		uint old_level = GetMetroElevation(t);
		if (level > old_level) {
			Money price = rail ? RailBuildCost(GetRailType(t)) * CountBits(GetTrackBits(t)) : _price[Price::BuildStationRail];
			cost.AddCost(price * METRO_ELEVATED_COST_PERCENT_PER_LEVEL / 100 * (level - old_level));
		}
		backup.push_back(BackupElevation(t));
		SetMetroElevation(t, level);
		if (rail) SetMetroRamp(t, false);
	}
	if (backup.empty()) return last_error;
	return FinishElevationChange(flags, backup, cost);
}

/** Whether rail track on the ground joins the edge @p dir of @p tile from outside (a ramp is needed there). */
static bool HasGroundTrackBeyond(TileIndex tile, DiagDirection dir)
{
	TileIndex next = TileAddByDiagDir(tile, dir);
	if (!IsValidTile(next) || IsMetroElevatedTile(next)) return false;
	return GetRailTrackBitsAtEdge(next, ReverseDiagDir(dir)) != TRACK_BIT_NONE;
}

/**
 * Raise a straight stretch of monorail track (and stations along it) to @p level; where it meets track on the
 * ground, its end tiles become ramps, one level per tile.
 * @param flags type of operation
 * @param tile one end
 * @param start other end
 * @param level #METRO_ELEVATED_MIN_LEVEL .. #METRO_ELEVATED_MAX_LEVEL
 */

/** Ramp choice at an end of a stretch. */
enum class RampChoice : uint8_t {
	Auto, ///< Where track on the ground joins.
	No,
	Yes,
};

/** Raise the stretch from @p start towards @p dir, @p length tiles; see #CmdMetroElevateLine. */
static CommandCost ElevateStretch(DoCommandFlags flags, TileIndex start, DiagDirection dir, uint length, uint8_t level, RampChoice start_choice, RampChoice end_choice)
{
	Axis axis = DiagDirToAxis(dir);
	TileIndex tile = start;
	for (uint i = 1; i < length; i++) tile = TileAddByDiagDir(tile, dir);
	bool ramp_start = start_choice == RampChoice::Yes || (start_choice == RampChoice::Auto && HasGroundTrackBeyond(start, ReverseDiagDir(dir)));
	bool ramp_end = end_choice == RampChoice::Yes || (end_choice == RampChoice::Auto && HasGroundTrackBeyond(tile, dir));
	if (length < (ramp_start ? level : 0u) + (ramp_end ? level : 0u)) return CommandCost(STR_METRO_ELEVATED_ERR_LINE_SHORT);

	CommandCost cost(ExpensesType::Construction);
	std::vector<ElevationBackup> backup;
	TileIndex t = start;
	for (uint i = 0; i < length; i++, t = TileAddByDiagDir(t, dir)) {
		bool ramp_up = ramp_start && i < level;
		bool ramp_down = ramp_end && length - 1 - i < level;
		bool rail = IsPlainRailTile(t);
		bool ok = rail ? GetTrackBits(t) == AxisToTrackBits(axis) : (HasStationTileRail(t) && GetRailStationAxis(t) == axis);
		if (ok && (ramp_up || ramp_down) && (!rail || HasSignals(t))) ok = false;
		if (!ok) {
			RestoreElevations(backup);
			return CommandCost(STR_METRO_ELEVATED_ERR_LINE_TRACK);
		}
		CommandCost ret = CheckElevatableTile(t);
		if (ret.Failed()) {
			RestoreElevations(backup);
			return ret;
		}
		bool ramp = ramp_up || ramp_down;
		uint new_level = ramp_up ? i : (ramp_down ? length - 1 - i : level);
		uint new_top = new_level + (ramp ? 1 : 0);
		uint old_top = GetMetroElevation(t) + (IsMetroRamp(t) ? 1 : 0);
		if (new_top > old_top) {
			Money price = rail ? RailBuildCost(GetRailType(t)) : _price[Price::BuildStationRail];
			cost.AddCost(price * METRO_ELEVATED_COST_PERCENT_PER_LEVEL / 100 * (new_top - old_top));
		}
		backup.push_back(BackupElevation(t));
		SetMetroElevation(t, new_level);
		if (rail) SetMetroRamp(t, ramp, ramp_up ? dir : ReverseDiagDir(dir));
	}
	return FinishElevationChange(flags, backup, cost);
}

CommandCost CmdMetroElevateLine(DoCommandFlags flags, TileIndex tile, TileIndex start, uint8_t level)
{
	if (!Company::IsValidID(_current_company)) return CMD_ERROR;
	if (start >= Map::Size() || level < METRO_ELEVATED_MIN_LEVEL || level > METRO_ELEVATED_MAX_LEVEL) return CMD_ERROR;
	if (start == tile || (TileX(start) != TileX(tile) && TileY(start) != TileY(tile))) return CommandCost(STR_METRO_ELEVATED_ERR_LINE);
	return ElevateStretch(flags, start, DiagdirBetweenTiles(start, tile), DistanceManhattan(start, tile) + 1, level, RampChoice::Auto, RampChoice::Auto);
}

/** Sets #_metro_elevated_build_level while the ordinary construction commands build for the elevated level. */
struct MetroElevatedBuildScope {
	AutoRestoreBackup<uint> level;

	explicit MetroElevatedBuildScope(uint new_level) : level(_metro_elevated_build_level, new_level) {}
};

/** Price of a new piece of track or platform, which costs @p price on the ground, at @p level. */
static Money GetElevatedPrice(Money price, uint level)
{
	return price * METRO_ELEVATED_COST_PERCENT_PER_LEVEL / 100 * level;
}

/** Common checks of the construction commands of the elevated level. */
static CommandCost CheckElevatedConstruction(uint level, RailType railtype)
{
	if (!Company::IsValidID(_current_company)) return CMD_ERROR;
	if (level < METRO_ELEVATED_MIN_LEVEL || level > METRO_ELEVATED_MAX_LEVEL) return CMD_ERROR;
	if (!ValParamRailType(railtype) || !IsMetroElevatedRailType(railtype)) return CommandCost(STR_METRO_ELEVATED_ERR_NOT_MONORAIL);
	return CommandCost();
}

/**
 * Whether something of the elevated level can be built on the tile: free flat land, or what is there stands at @p level.
 * Used by the ordinary construction commands while #_metro_elevated_build_level is set.
 */
CommandCost MetroCheckElevatedSite(TileIndex tile, uint level)
{
	if (IsMetroRamp(tile)) return CommandCost(STR_METRO_ELEVATED_ERR_RAMP_HERE);
	if (IsMetroElevatedTile(tile)) return GetMetroElevation(tile) == level ? CommandCost() : CommandCost(STR_METRO_ELEVATED_ERR_HEIGHT);
	if (GetTileSlope(tile) != SLOPE_FLAT) return CommandCost(STR_METRO_ELEVATED_ERR_FLAT);
	if (IsBridgeAbove(tile)) return CommandCost(STR_ERROR_MUST_DEMOLISH_BRIDGE_FIRST);
	if (IsTileType(tile, TileType::Railway) || HasStationTileRail(tile)) return CommandCost(STR_METRO_ELEVATED_ERR_GROUND_TRACK);
	if (IsTileType(tile, TileType::Road)) return CommandCost(STR_ERROR_MUST_REMOVE_ROAD_FIRST);
	return CommandCost();
}

/**
 * Check that new track @p bits on @p tile meets the neighbouring track at the same height: on the ground, or at
 * #_metro_elevated_build_level.
 */
CommandCost MetroCheckNewTrackEdges(TileIndex tile, TrackBits bits)
{
	if (_metro_elevated_build_level == METRO_ELEVATED_BUILD_RAMP) return CommandCost(); // The ramp checks its ends.
	if (_metro_elevated_build_level == 0) return MetroCheckTrackEdges(tile, bits);
	const int deck = (GetTileZ(tile) + _metro_elevated_build_level) * TILE_HEIGHT;
	for (DiagDirection dir : EnumRange(DiagDirection::End)) {
		if ((bits & DiagdirReachesTracks(ReverseDiagDir(dir))) == TRACK_BIT_NONE) continue;
		CommandCost ret = MetroCheckEdgeAgainstZ(tile, dir, deck);
		if (ret.Failed()) return ret;
	}
	return CommandCost();
}

/** Build one piece of elevated track; the tile is free or carries track at the same level. */
static CommandCost BuildElevatedPiece(DoCommandFlags flags, TileIndex tile, uint level, RailType railtype, Track track)
{
	CommandCost ret = MetroCheckElevatedSite(tile, level);
	if (ret.Failed()) return ret;
	{
		MetroElevatedBuildScope scope(level);
		ret = Command<Commands::BuildRail>::Do(flags, tile, railtype, track, BuildRailTrackFlags{});
	}
	if (ret.Failed()) return ret;
	if (flags.Test(DoCommandFlag::Execute)) MarkTileDirtyByTile(tile, VMDF_NONE, METRO_ELEVATED_MAX_LEVEL + 1);
	ret.AddCost(GetElevatedPrice(RailBuildCost(railtype), level));
	return ret;
}

/** Straight elevated track without signals at @p level, which the head of a span can replace. */
bool MetroIsSpanHeadTrack(TileIndex tile, Axis axis, uint level)
{
	return IsPlainRailTile(tile) && !IsMetroRamp(tile) && GetMetroElevation(tile) == level && GetTrackBits(tile) == AxisToTrackBits(axis) &&
			!HasSignals(tile) && IsTileOwner(tile, _current_company);
}

/** Head of an elevated span along @p axis at @p level. */
static bool IsElevatedSpanHead(TileIndex tile, Axis axis, uint level)
{
	return IsBridgeTile(tile) && GetMetroElevation(tile) == level && DiagDirToAxis(GetTunnelBridgeDirection(tile)) == axis;
}

/** Whether an elevated span along @p axis passes over the tile. */
static bool IsUnderElevatedSpan(TileIndex tile, Axis axis)
{
	return IsBridgeAbove(tile) && GetBridgeAxis(tile) == axis && GetMetroElevation(GetNorthernBridgeEnd(tile)) != 0;
}

/** What an elevated straight line meets on a tile. */
enum class LineTile : uint8_t {
	Present,   ///< The line is already there.
	Free,      ///< A new piece can stand here.
	Joinable,  ///< Elevated track in other directions: a junction.
	Obstacle,  ///< To be passed over by a span.
};

/** Classify a tile on the way of a straight elevated line at @p level over the ground at @p ground_z. */
static LineTile GetLineTile(TileIndex tile, Axis axis, uint level, int ground_z)
{
	if (IsUnderElevatedSpan(tile, axis) || IsElevatedSpanHead(tile, axis, level)) return LineTile::Present;
	if (GetTileZ(tile) != ground_z || MetroCheckElevatedSite(tile, level).Failed()) return LineTile::Obstacle;
	if (IsMetroElevatedTile(tile)) {
		if (!IsTileOwner(tile, _current_company)) return LineTile::Obstacle;
		if (HasStationTileRail(tile)) return GetRailStationAxis(tile) == axis ? LineTile::Present : LineTile::Obstacle;
		if (!IsPlainRailTile(tile)) return LineTile::Obstacle;
		return (GetTrackBits(tile) & AxisToTrackBits(axis)) != TRACK_BIT_NONE ? LineTile::Present : LineTile::Joinable;
	}
	return IsTileType(tile, TileType::Clear) || IsTileType(tile, TileType::Trees) ? LineTile::Free : LineTile::Obstacle;
}

/** Whether a span can pass over the tile at @p bridge_height (levels). */
static CommandCost CheckLineSpanTile(TileIndex tile, int bridge_height)
{
	if (IsBridgeAbove(tile)) return CommandCost(STR_ERROR_MUST_DEMOLISH_BRIDGE_FIRST);
	if (IsMetroElevatedTile(tile)) return CommandCost(STR_METRO_ELEVATED_ERR_OVER_ELEVATED);
	if (GetTileMaxZ(tile) >= bridge_height) return CommandCost(STR_ERROR_BRIDGE_TOO_LOW_FOR_TERRAIN);
	switch (GetTileType(tile)) {
		case TileType::Clear: case TileType::Trees: case TileType::Road: return CommandCost();
		case TileType::Railway: if (IsPlainRail(tile)) return CommandCost(); break;
		case TileType::Water: if (IsWater(tile) || IsCoast(tile)) return CommandCost(); break;
		case TileType::House: return MetroCheckBridgeAboveHouse(tile, bridge_height);
		default: break;
	}
	return CommandCost(STR_METRO_ELEVATED_ERR_LINE_BLOCKED);
}

/** Build a straight elevated line: track on free land, spans over what is in the way. */
static CommandCost BuildElevatedStraight(DoCommandFlags flags, TileIndex start, TileIndex end, uint level, RailType railtype, Axis axis)
{
	DiagDirection dir = start == end ? AxisToDiagDir(axis) : DiagdirBetweenTiles(start, end);
	std::vector<TileIndex> tiles;
	/* An obstacle at an end can be passed when the line beside it is already there. */
	TileIndex before = TileAddByDiagDir(start, ReverseDiagDir(dir));
	TileIndex after = TileAddByDiagDir(end, dir);
	if (IsValidTile(before) && MetroIsSpanHeadTrack(before, axis, level)) tiles.push_back(before);
	for (TileIndex t = start;; t = TileAddByDiagDir(t, dir)) {
		tiles.push_back(t);
		if (t == end) break;
	}
	if (IsValidTile(after) && MetroIsSpanHeadTrack(after, axis, level)) tiles.push_back(after);

	/* The height of the line: of the track beside it, else of the first tile that can carry it. */
	int ground_z = GetTileZ(start);
	for (TileIndex t : tiles) {
		if (GetTileSlope(t) != SLOPE_FLAT || IsTileType(t, TileType::Water)) continue;
		ground_z = GetTileZ(t);
		break;
	}

	std::vector<LineTile> what;
	for (TileIndex t : tiles) what.push_back(GetLineTile(t, axis, level, ground_z));
	/* Obstacles at the ends have no pillar behind them: the line starts and ends beside them. */
	auto is_obstacle = [](LineTile w) { return w == LineTile::Obstacle; };
	const size_t first = std::ranges::find_if_not(what, is_obstacle) - what.begin();
	if (first == what.size()) {
		CommandCost ret;
		for (size_t i = 0; i < tiles.size() && ret.Succeeded(); i++) ret = CheckLineSpanTile(tiles[i], ground_z + level);
		return ret.Failed() ? ret : CommandCost(STR_METRO_ELEVATED_ERR_LINE_ENDS);
	}
	while (is_obstacle(what.back())) {
		what.pop_back();
		tiles.pop_back();
	}
	what.erase(what.begin(), what.begin() + first);
	tiles.erase(tiles.begin(), tiles.begin() + first);
	const uint count = static_cast<uint>(tiles.size());
	auto head = [&](uint i) { return what[i] == LineTile::Free || (what[i] == LineTile::Present && MetroIsSpanHeadTrack(tiles[i], axis, level)); };

	CommandCost total(ExpensesType::Construction);
	CommandCost error(STR_ERROR_ALREADY_BUILT);
	bool done = false;
	std::vector<bool> built(count, false); // Heads of the spans.
	for (uint i = 0; i < count; i++) {
		if (what[i] == LineTile::Present || built[i]) continue;
		if (what[i] != LineTile::Obstacle) {
			/* The tile before an obstacle becomes the head of the span. */
			if (what[i] == LineTile::Free && i + 1 < count && what[i + 1] == LineTile::Obstacle) {
				uint last = i + 1;
				while (last + 1 < count && (what[last + 1] == LineTile::Obstacle || (last + 2 < count && what[last + 1] == LineTile::Free && what[last + 2] == LineTile::Obstacle))) last++;
				if (last + 1 < count && head(last + 1)) continue; // Built with the span.
			}
			CommandCost ret = BuildElevatedPiece(flags, tiles[i], level, railtype, AxisToTrack(axis));
			if (ret.Failed()) {
				error = ret;
				if (done || ret.GetErrorMessage() == STR_METRO_ELEVATED_ERR_HEIGHT) break; // No gap beside track at another height.
				continue;
			}
			total.AddCost(ret.GetCost());
			done = true;
			continue;
		}

		/* A run of obstacles; a single free tile between two of them has no room for two heads and is passed over as well. */
		uint last = i;
		while (last + 1 < count && (what[last + 1] == LineTile::Obstacle || (last + 2 < count && what[last + 1] == LineTile::Free && what[last + 2] == LineTile::Obstacle))) last++;
		CommandCost ret;
		for (uint j = i; j <= last && ret.Succeeded(); j++) ret = CheckLineSpanTile(tiles[j], ground_z + level);
		if (ret.Succeeded() && (i == 0 || last + 1 >= count || !head(i - 1) || built[i - 1] || !head(last + 1))) ret = CommandCost(STR_METRO_ELEVATED_ERR_LINE_ENDS);
		if (ret.Succeeded()) ret = CmdMetroBuildElevatedSpan(flags, tiles[last + 1], tiles[i - 1], level, railtype);
		if (ret.Failed()) {
			/* Up to the obstacle, as with track on the ground. */
			error = ret;
			if (i > 0 && what[i - 1] == LineTile::Free && !built[i - 1]) {
				ret = BuildElevatedPiece(flags, tiles[i - 1], level, railtype, AxisToTrack(axis));
				if (ret.Succeeded()) {
					total.AddCost(ret.GetCost());
					done = true;
				}
			}
			if (done) break;
			i = last;
			continue;
		}
		total.AddCost(ret.GetCost());
		done = true;
		built[i - 1] = built[last + 1] = true;
		i = last;
	}
	return done ? total : error;
}

/** Remove elevated track (and spans, which go as a whole) along @p pieces; what is on the ground stays. */
static CommandCost RemoveElevatedPieces(DoCommandFlags flags, const std::vector<std::pair<TileIndex, TrackBits>> &pieces)
{
	CommandCost total(ExpensesType::Construction);
	CommandCost error(STR_ERROR_THERE_IS_NO_RAILROAD_TRACK);
	bool done = false;
	std::vector<TileIndex> spans;
	for (auto [tile, bit] : pieces) {
		CommandCost ret;
		if (bit == TRACK_BIT_X || bit == TRACK_BIT_Y) {
			Axis axis = bit == TRACK_BIT_X ? Axis::X : Axis::Y;
			TileIndex span = IsUnderElevatedSpan(tile, axis) ? GetNorthernBridgeEnd(tile) : tile;
			if (IsBridgeTile(span) && IsMetroElevatedTile(span) && DiagDirToAxis(GetTunnelBridgeDirection(span)) == axis) {
				if (std::ranges::find(spans, span) != spans.end()) continue;
				spans.push_back(span);
				spans.push_back(GetOtherTunnelBridgeEnd(span));
				ret = Command<Commands::LandscapeClear>::Do(DoCommandFlags{flags}.Reset(DoCommandFlag::Auto), span);
				if (ret.Failed()) {
					error = ret;
					continue;
				}
				total.AddCost(ret.GetCost());
				done = true;
				continue;
			}
		}
		if (!IsPlainRailTile(tile) || !IsMetroElevatedTile(tile) || (GetTrackBits(tile) & bit) == TRACK_BIT_NONE) continue;
		ret = Command<Commands::RemoveRail>::Do(flags, tile, FindFirstTrack(bit));
		if (ret.Failed()) {
			error = ret;
			continue;
		}
		if (flags.Test(DoCommandFlag::Execute)) MarkTileDirtyByTile(tile, VMDF_NONE, METRO_ELEVATED_MAX_LEVEL + 1);
		total.AddCost(ret.GetCost());
		done = true;
	}
	return done ? total : error;
}

/**
 * Build or remove elevated monorail track, as with track on the ground: one piece on one tile, or a line along X, Y
 * or a diagonal. Straight lines pass over roads, rails, water, slopes and low houses with spans.
 * @param flags type of operation
 * @param tile end tile
 * @param start start tile
 * @param level height
 * @param railtype monorail type
 * @param track the piece on the start tile
 * @param remove remove instead of build
 */
CommandCost CmdMetroBuildElevatedTrack(DoCommandFlags flags, TileIndex tile, TileIndex start, uint8_t level, RailType railtype, Track track, bool remove)
{
	CommandCost ret = CheckElevatedConstruction(level, railtype);
	if (ret.Failed()) return ret;
	if (start >= Map::Size() || !IsValidTrack(track)) return CMD_ERROR;
	std::vector<std::pair<TileIndex, TrackBits>> pieces = MetroGetLinePieces(start, tile, track);
	if (pieces.empty()) return CommandCost(STR_METRO_ELEVATED_ERR_LINE);
	if (remove) return RemoveElevatedPieces(flags, pieces);
	if (IsDiagonalTrack(track)) return BuildElevatedStraight(flags, start, tile, level, railtype, track == TRACK_X ? Axis::X : Axis::Y);

	CommandCost total(ExpensesType::Construction);
	CommandCost error(STR_ERROR_ALREADY_BUILT);
	bool done = false;
	for (auto [t, bit] : pieces) {
		ret = BuildElevatedPiece(flags, t, level, railtype, FindFirstTrack(bit));
		if (ret.Failed()) {
			if (ret.GetErrorMessage() == STR_ERROR_ALREADY_BUILT) continue;
			error = ret;
			if (done) break;
			continue;
		}
		total.AddCost(ret.GetCost());
		done = true;
	}
	return done ? total : error;
}

/**
 * Build a ramp of the elevated monorail from the ground up to @p level, one level per tile.
 * @param flags type of operation
 * @param tile the lowest tile
 * @param level height of its upper end
 * @param railtype monorail type
 * @param up direction in which it rises
 */
CommandCost CmdMetroBuildElevatedRamp(DoCommandFlags flags, TileIndex tile, uint8_t level, RailType railtype, DiagDirection up)
{
	CommandCost ret = CheckElevatedConstruction(level, railtype);
	if (ret.Failed()) return ret;
	if (!IsValidDiagDirection(up)) return CMD_ERROR;
	const Axis axis = DiagDirToAxis(up);
	const int ground_z = GetTileZ(tile);

	std::vector<TileIndex> tiles;
	for (TileIndex t = tile; tiles.size() < level; t = TileAddByDiagDir(t, up)) {
		if (!IsValidTile(t)) return CommandCost(STR_ERROR_TOO_CLOSE_TO_EDGE_OF_MAP);
		if (IsMetroRamp(t)) return CommandCost(STR_METRO_ELEVATED_ERR_RAMP_HERE);
		if (GetTileSlope(t) != SLOPE_FLAT || GetTileZ(t) != ground_z) return CommandCost(STR_METRO_ELEVATED_ERR_FLAT);
		if (IsBridgeAbove(t)) return CommandCost(STR_ERROR_MUST_DEMOLISH_BRIDGE_FIRST);
		if (IsTileType(t, TileType::Road)) return CommandCost(STR_ERROR_MUST_REMOVE_ROAD_FIRST);
		if (IsPlainRailTile(t)) {
			/* Straight track becomes the ramp. */
			ret = CheckElevatableTile(t);
			if (ret.Failed()) return ret;
			if (GetTrackBits(t) != AxisToTrackBits(axis)) return CommandCost(STR_METRO_ELEVATED_ERR_LINE_TRACK);
			if (HasSignals(t)) return CommandCost(STR_ERROR_MUST_REMOVE_SIGNALS_FIRST);
		}
		tiles.push_back(t);
	}
	ret = MetroCheckEdgeAgainstZ(tiles.front(), ReverseDiagDir(up), ground_z * TILE_HEIGHT);
	if (ret.Failed()) return ret;
	ret = MetroCheckEdgeAgainstZ(tiles.back(), up, (ground_z + level) * TILE_HEIGHT);
	if (ret.Failed()) return ret;

	CommandCost cost(ExpensesType::Construction);
	for (uint i = 0; i < level; i++) {
		TileIndex t = tiles[i];
		if (!IsPlainRailTile(t)) {
			MetroElevatedBuildScope scope(METRO_ELEVATED_BUILD_RAMP);
			ret = Command<Commands::BuildRail>::Do(flags, t, railtype, AxisToTrack(axis), BuildRailTrackFlags{});
			if (ret.Failed()) return ret;
			cost.AddCost(ret.GetCost());
		}
		cost.AddCost(GetElevatedPrice(RailBuildCost(railtype), i + 1));
	}
	if (flags.Test(DoCommandFlag::Execute)) {
		for (uint i = 0; i < level; i++) {
			SetMetroElevation(tiles[i], i);
			SetMetroRamp(tiles[i], true, up);
			MarkTileDirtyByTile(tiles[i], VMDF_NONE, METRO_ELEVATED_MAX_LEVEL + 1);
			YapfNotifyTrackLayoutChange(tiles[i], AxisToTrack(axis));
		}
	}
	return cost;
}

/** Build a depot of the elevated monorail; see #CmdBuildTrainDepot. */
CommandCost CmdMetroBuildElevatedDepot(DoCommandFlags flags, TileIndex tile, uint8_t level, RailType railtype, DiagDirection dir)
{
	CommandCost ret = CheckElevatedConstruction(level, railtype);
	if (ret.Failed()) return ret;
	{
		MetroElevatedBuildScope scope(level);
		ret = Command<Commands::BuildRailDepot>::Do(flags, tile, railtype, dir);
	}
	if (ret.Failed()) return ret;
	if (flags.Test(DoCommandFlag::Execute)) MarkTileDirtyByTile(tile, VMDF_NONE, METRO_ELEVATED_MAX_LEVEL + 1);
	ret.AddCost(GetElevatedPrice(RailBuildCost(railtype), level));
	return ret;
}

/** Build a station of the elevated monorail; see #CmdBuildRailStation. */
CommandCost CmdMetroBuildElevatedStation(DoCommandFlags flags, TileIndex tile, uint8_t level, RailType railtype, Axis axis, uint8_t numtracks, uint8_t plat_len, StationClassID spec_class, uint16_t spec_index, StationID station_to_join, bool adjacent)
{
	CommandCost ret = CheckElevatedConstruction(level, railtype);
	if (ret.Failed()) return ret;
	{
		MetroElevatedBuildScope scope(level);
		ret = Command<Commands::BuildRailStation>::Do(flags, tile, railtype, axis, numtracks, plat_len, spec_class, spec_index, station_to_join, adjacent);
	}
	if (ret.Failed()) return ret;
	if (flags.Test(DoCommandFlag::Execute)) {
		TileArea area(tile, axis == Axis::X ? plat_len : numtracks, axis == Axis::X ? numtracks : plat_len);
		for (TileIndex t : area) MarkTileDirtyByTile(t, VMDF_NONE, METRO_ELEVATED_MAX_LEVEL + 1);
	}
	ret.AddCost(GetElevatedPrice(_price[Price::BuildStationRail], level) * (numtracks * plat_len));
	return ret;
}

/** The fastest bridge type available for a span of @p length tiles, or MAX_BRIDGES. */
static BridgeType GetElevatedSpanBridgeType(uint length)
{
	BridgeType best = MAX_BRIDGES;
	for (BridgeType b = 0; b < MAX_BRIDGES; b++) {
		if (CheckBridgeAvailability(b, length).Failed()) continue;
		if (best == MAX_BRIDGES || GetBridgeSpec(b)->speed > GetBridgeSpec(best)->speed) best = b;
	}
	return best;
}

/**
 * Build a span of the elevated monorail: a bridge at @p level between two elevated bridge heads (pillars).
 * @param flags type of operation
 * @param tile one end
 * @param start other end
 * @param level height of the span
 * @param railtype monorail type
 */
CommandCost CmdMetroBuildElevatedSpan(DoCommandFlags flags, TileIndex tile, TileIndex start, uint8_t level, RailType railtype)
{
	if (!Company::IsValidID(_current_company)) return CMD_ERROR;
	if (start >= Map::Size() || level < METRO_ELEVATED_MIN_LEVEL || level > METRO_ELEVATED_MAX_LEVEL) return CMD_ERROR;
	if (!IsMetroElevatedRailType(railtype) || !ValParamRailType(railtype)) return CommandCost(STR_METRO_ELEVATED_ERR_NOT_MONORAIL);
	if (start == tile || (TileX(start) != TileX(tile) && TileY(start) != TileY(tile))) return CommandCost(STR_ERROR_START_AND_END_MUST_BE_IN);
	uint length = DistanceManhattan(start, tile) - 1;
	if (length > METRO_ELEVATED_MAX_SPAN) return CommandCost(STR_METRO_ELEVATED_ERR_SPAN_LENGTH);
	for (TileIndex head : {start, tile}) {
		if (GetTileSlope(head) != SLOPE_FLAT) return CommandCost(STR_METRO_ELEVATED_ERR_FLAT);
	}
	BridgeType type = GetElevatedSpanBridgeType(length);
	if (type == MAX_BRIDGES) return CommandCost(STR_ERROR_CAN_T_BUILD_BRIDGE_HERE);

	/* The heads continue track at the deck height on their outer sides. */
	DiagDirection outward = DiagdirBetweenTiles(tile, start);
	int deck_start = (GetTileZ(start) + level) * TILE_HEIGHT;
	int deck_end = (GetTileZ(tile) + level) * TILE_HEIGHT;
	CommandCost ret = MetroCheckEdgeAgainstZ(start, outward, deck_start);
	if (ret.Failed()) return ret;
	ret = MetroCheckEdgeAgainstZ(tile, ReverseDiagDir(outward), deck_end);
	if (ret.Failed()) return ret;

	_metro_elevated_bridge_level = level;
	CommandCost cost = Command<Commands::BuildBridge>::Do(flags, tile, start, TransportType::Rail, type, railtype, BuildBridgeFlags::None);
	_metro_elevated_bridge_level = 0;
	if (cost.Failed()) return cost;
	return CommandCost(cost.GetExpensesType(), cost.GetCost() * METRO_ELEVATED_SPAN_COST_PERCENT / 100);
}

/**
 * Whether track or a road along @p axis on @p tile would cross under the elevated line that stands there.
 * That needs the line to be straight on the tile, or the head of a span.
 */
bool MetroCanPassUnder(TileIndex tile, Axis axis)
{
	const uint level = GetMetroElevation(tile);
	if (level == 0 || IsMetroRamp(tile)) return false;
	const Axis line = OtherAxis(axis);
	return IsElevatedSpanHead(tile, line, level) || (IsPlainRailTile(tile) && GetTrackBits(tile) == AxisToTrackBits(line));
}

/**
 * Turn the elevated track on @p tile into the middle of a span, so that track or a road can pass on the ground.
 * Spans that end here or beside the tile become one with the new span.
 * @param flags type of operation
 * @param tile tile for which #MetroCanPassUnder holds
 */
CommandCost MetroMakePassageUnder(DoCommandFlags flags, TileIndex tile)
{
	const uint level = GetMetroElevation(tile);
	const RailType railtype = GetRailType(tile);
	const bool is_head = IsBridgeTile(tile);
	const Axis line = is_head ? DiagDirToAxis(GetTunnelBridgeDirection(tile)) : (GetTrackBits(tile) == TRACK_BIT_X ? Axis::X : Axis::Y);

	CommandCost ret = CheckTileOwnership(tile);
	if (ret.Failed()) return ret;
	if (!is_head) {
		if (HasSignals(tile)) return CommandCost(STR_ERROR_MUST_REMOVE_SIGNALS_FIRST);
		ret = EnsureNoVehicleOnGround(tile);
		if (ret.Failed()) return ret;
	}

	std::vector<TileIndex> spans; // Present spans that become part of the new one.
	TileIndex ends[2];
	const DiagDirection south = AxisToDiagDir(line);
	for (uint i = 0; i < 2; i++) {
		DiagDirection side = i == 0 ? ReverseDiagDir(south) : south;
		TileIndex span = is_head && GetTunnelBridgeDirection(tile) == side ? tile : TileAddByDiagDir(tile, side);
		if (!IsValidTile(span)) return CommandCost(STR_METRO_ELEVATED_ERR_PASSAGE);
		if (MetroIsSpanHeadTrack(span, line, level)) {
			ret = EnsureNoVehicleOnGround(span);
			if (ret.Failed()) return ret;
			ends[i] = span;
			continue;
		}
		if (!IsElevatedSpanHead(span, line, level) || GetTunnelBridgeDirection(span) != side || !IsTileOwner(span, _current_company)) return CommandCost(STR_METRO_ELEVATED_ERR_PASSAGE);
		if (IsTunnelBridgeWithSignalSimulation(span)) return CommandCost(STR_ERROR_MUST_REMOVE_SIGNALS_FIRST);
		ends[i] = GetOtherTunnelBridgeEnd(span);
		ret = TunnelBridgeIsFree(span, ends[i]);
		if (ret.Failed()) return ret;
		spans.push_back(span);
	}
	const uint length = DistanceManhattan(ends[0], ends[1]) - 1;
	if (length > METRO_ELEVATED_MAX_SPAN) return CommandCost(STR_METRO_ELEVATED_ERR_SPAN_LENGTH);
	if (GetElevatedSpanBridgeType(length) == MAX_BRIDGES) return CommandCost(STR_ERROR_CAN_T_BUILD_BRIDGE_HERE);

	if (flags.Test(DoCommandFlag::Execute)) {
		UpdateSignalsInBuffer(); // A span built earlier in the same command may be taken down here.
		const DoCommandFlags exec = DoCommandFlags{flags}.Reset(DoCommandFlag::Auto);
		for (TileIndex span : spans) {
			ret = Command<Commands::LandscapeClear>::Do(exec, span);
			if (ret.Failed()) return ret;
		}
		if (!is_head) {
			ret = Command<Commands::RemoveRail>::Do(exec, tile, AxisToTrack(line));
			if (ret.Failed()) return ret;
		}
		ret = CmdMetroBuildElevatedSpan(exec, ends[1], ends[0], level, railtype);
		if (ret.Failed()) return ret;
	}
	/* A fixed price: the parts taken down are used again. */
	return CommandCost(ExpensesType::Construction, GetElevatedPrice(RailBuildCost(railtype), level) * (length + 2));
}

/* ---------------------------------------------------------------------------------------------- */
/* Saves                                                                                          */
/* ---------------------------------------------------------------------------------------------- */

/** Saves from before the elevated monorail: clear the bits it uses (they had no meaning). */
void MetroElevatedAfterLoad()
{
	for (TileIndex t(0); t < Map::Size(); t++) {
		switch (GetTileType(t)) {
			case TileType::Railway:
				SB(_me[t].m8, 12, 4, 0);
				break;
			case TileType::Station:
				if (HasStationRail(t)) SB(_me[t].m8, 12, 2, 0);
				break;
			case TileType::TunnelBridge:
				if (IsBridge(t) && GetTunnelBridgeTransportType(t) == TransportType::Rail) SB(_me[t].m7, 0, 2, 0);
				break;
			default:
				break;
		}
	}
}

/* ---------------------------------------------------------------------------------------------- */
/* Construction window                                                                            */
/* ---------------------------------------------------------------------------------------------- */

/** Height of a row of a tool list: the icon or the text, whichever is higher. */
uint MetroToolRowHeight()
{
	return std::max<uint>(GetCharacterHeight(FontSize::Normal), GetSpriteSize(SPR_IMG_RAIL_NE).height) + ScaleGUITrad(2);
}

/** Width of the column with the icons of a tool list. */
int MetroToolIconColumnWidth()
{
	return std::max(GetSpriteSize(SPR_IMG_RAIL_NE).width, GetSpriteSize(SPR_IMG_BRIDGE).width) + ScaleGUITrad(4);
}

/**
 * Draw a row of a tool list: highlight if selected, the icon in a column at the start, then the text.
 * @param row rectangle of the row (inside the frame)
 */
void DrawMetroToolRow(const Rect &row, SpriteID sprite, std::string_view text, bool available, bool selected, Colours colour)
{
	if (selected) GfxFillRect(row.left, row.top, row.right, row.bottom, PixelColour{GetColourGradient(colour, Shade::Lighter)});
	bool rtl = _current_text_dir == TD_RTL;
	int column = MetroToolIconColumnWidth();
	Dimension d = GetSpriteSize(sprite);
	int x = rtl ? row.right - column + (column - static_cast<int>(d.width)) / 2 : row.left + (column - static_cast<int>(d.width)) / 2;
	DrawSprite(sprite, available ? PAL_NONE : PALETTE_TO_GREY, x, CentreBounds(row.top, row.bottom + 1, d.height));
	Rect tr = row.Indent(column + WidgetDimensions::scaled.hsep_normal, rtl);
	DrawString(tr.left, tr.right, CentreBounds(row.top, row.bottom + 1, GetCharacterHeight(FontSize::Normal)), text, available ? TextColour::Black : TextColour::Grey);
}

/** Rows of the elevated tools. */
enum MetroElevatedRow : int {
	MER_TRACK,    ///< Track, with spans over what is in the way.
	MER_RAMP,     ///< Ramp between the ground and the elevated level.
	MER_DEPOT,    ///< Depot.
	MER_WAYPOINT, ///< Waypoint.
	MER_STATION,  ///< Station.
	MER_SIGNALS,  ///< Signals.
	MER_SPAN,     ///< Span between two pillars.
	MER_REMOVE,   ///< Remove track, signals and stations.
	MER_RAISE,    ///< Raise what stands on the ground.
	MER_LOWER,    ///< Lower to the ground.
	MER_COUNT,
};

/** Construction of the elevated monorail: the buttons of the rail toolbar, only lowering is a tool of its own. */
struct MetroElevatedTools : MetroLevelTools {
	RailType railtype;

	explicit MetroElevatedTools(RailType railtype) : railtype(railtype) {}

	int RowCount() const override { return MER_COUNT; }
	StringID Hint() const override { return STR_METRO_ELEVATED_TOOLBAR_HINT; }

	WidgetID RowWidget(int row) const override
	{
		static const WidgetID widgets[MER_COUNT] = {
			WID_RAT_AUTORAIL, WID_RAT_BUILD_TUNNEL, WID_RAT_BUILD_DEPOT, WID_RAT_BUILD_WAYPOINT, WID_RAT_BUILD_STATION,
			WID_RAT_BUILD_SIGNALS, WID_RAT_BUILD_BRIDGE, WID_RAT_REMOVE, WID_RAT_CONVERT_RAIL, INVALID_WIDGET,
		};
		return widgets[row];
	}

	SpriteID GetRowSprite(int row) const override
	{
		const RailTypeInfo *rti = GetRailTypeInfo(this->railtype);
		switch (row) {
			case MER_TRACK: return rti->gui_sprites.auto_rail;
			case MER_RAMP: return MetroSprite(MetroSpriteId::IconElevRamp, SPR_IMG_TERRAFORM_UP);
			case MER_DEPOT: return rti->gui_sprites.build_depot;
			case MER_WAYPOINT: return SPR_IMG_WAYPOINT;
			case MER_STATION: return SPR_IMG_RAIL_STATION;
			case MER_SIGNALS: return SPR_IMG_RAIL_SIGNALS;
			case MER_SPAN: return MetroSprite(MetroSpriteId::IconElevSpan, SPR_IMG_BRIDGE);
			case MER_REMOVE: return SPR_IMG_REMOVE;
			case MER_RAISE: return MetroSprite(MetroSpriteId::IconElevRaise, SPR_IMG_TERRAFORM_UP);
			case MER_LOWER: return MetroSprite(MetroSpriteId::IconElevLower, SPR_IMG_TERRAFORM_DOWN);
			default: NOT_REACHED();
		}
	}

	std::string GetRowText(int row, bool &available) const override
	{
		available = true;
		const uint level = MetroElevatedToolLevel();
		switch (row) {
			case MER_TRACK: return GetString(STR_METRO_ELEVATED_ROW_BUILD, RailBuildCost(this->railtype) * (100 + METRO_ELEVATED_COST_PERCENT_PER_LEVEL * level) / 100);
			case MER_RAMP: return GetString(STR_METRO_ELEVATED_ROW_RAMP, level);
			case MER_DEPOT: return GetString(STR_METRO_ELEVATED_ROW_DEPOT);
			case MER_WAYPOINT: return GetString(STR_METRO_ELEVATED_ROW_WAYPOINT);
			case MER_STATION: return GetString(STR_METRO_ELEVATED_ROW_STATION);
			case MER_SIGNALS: return GetString(STR_METRO_ELEVATED_ROW_SIGNALS);
			case MER_SPAN: return GetString(STR_METRO_ELEVATED_ROW_SPAN, METRO_ELEVATED_MAX_SPAN);
			case MER_REMOVE: return GetString(STR_METRO_ELEVATED_ROW_REMOVE);
			case MER_RAISE: return GetString(STR_METRO_ELEVATED_ROW_RAISE);
			case MER_LOWER: return GetString(STR_METRO_ELEVATED_ROW_LOWER);
			default: NOT_REACHED();
		}
	}

	bool Click(Window *w, int row) override
	{
		if (row != MER_LOWER) return this->selected >= 0; // The toolbar does the others.
		if (this->selected == row) {
			ResetObjectToPlace();
			return false;
		}
		SetObjectToPlaceWnd(SPR_CURSOR_LOWERLAND_FIRST, PAL_NONE, HT_RECT, w);
		this->selected = row;
		return true;
	}

	void PlaceObject(TileIndex tile) override
	{
		if (this->selected == MER_LOWER) VpStartPlaceSizing(tile, VPM_X_AND_Y, DDSP_METRO_ELEVATED_LOWER);
	}

	bool PlaceMouseUp(ViewportDragDropSelectionProcess select_proc, TileIndex start_tile, TileIndex end_tile) override
	{
		switch (select_proc) {
			case DDSP_METRO_ELEVATED_RAISE: {
				/* A straight stretch gets ramps where it meets track on the ground. */
				const uint8_t level = MetroElevatedToolLevel();
				if (start_tile != end_tile && (TileX(start_tile) == TileX(end_tile) || TileY(start_tile) == TileY(end_tile))) {
					Command<Commands::MetroElevateLine>::Post(STR_METRO_ELEVATED_ERR_CANT_RAISE, CommandCallback::PlaySound_CONSTRUCTION_RAIL, end_tile, start_tile, level);
				} else {
					Command<Commands::MetroElevateRail>::Post(STR_METRO_ELEVATED_ERR_CANT_RAISE, CommandCallback::PlaySound_CONSTRUCTION_RAIL, end_tile, start_tile, level);
				}
				return true;
			}
			case DDSP_METRO_ELEVATED_LOWER:
				Command<Commands::MetroElevateRail>::Post(STR_METRO_ELEVATED_ERR_CANT_LOWER, CommandCallback::PlaySound_CONSTRUCTION_RAIL, end_tile, start_tile, 0);
				return true;
			case DDSP_METRO_ELEVATED_SPAN:
				Command<Commands::MetroBuildElevatedSpan>::Post(STR_METRO_ELEVATED_ERR_CANT_SPAN, CommandCallback::PlaySound_CONSTRUCTION_RAIL, end_tile, start_tile, MetroElevatedToolLevel(), this->railtype);
				return true;
			default:
				return false;
		}
	}
};

std::unique_ptr<MetroLevelTools> MetroMakeElevatedTools(RailType railtype)
{
	return std::make_unique<MetroElevatedTools>(railtype);
}

void ShowMetroElevatedToolbar(RailType railtype)
{
	if (!IsMetroElevatedAvailable(railtype)) return;
	ShowRailToolbarAtMetroLevel(railtype, METRO_BUILD_LEVEL_ELEVATED);
}

/* ---------------------------------------------------------------------------------------------- */
/* Console                                                                                        */
/* ---------------------------------------------------------------------------------------------- */

static std::optional<TileIndex> ParseConsoleTile(std::string_view x, std::string_view y)
{
	auto tx = ParseInteger<uint>(x);
	auto ty = ParseInteger<uint>(y);
	if (!tx.has_value() || !ty.has_value() || *tx >= Map::SizeX() || *ty >= Map::SizeY()) return std::nullopt;
	return TileXY(*tx, *ty);
}

/** Company of the console commands: the local one, else the first (tests without a window). */
static CompanyID GetConsoleCompany()
{
	if (Company::IsValidID(_local_company)) return _local_company;
	for (const Company *c : Company::Iterate()) return c->index;
	return CompanyID::Invalid();
}

/** Run a command for the local company from the console; prints the error. */
template <Commands Tcmd, typename... Targs>
static void ConsoleCommand(Targs... args)
{
	Backup<CompanyID> cur_company(_current_company, GetConsoleCompany(), FILE_LINE);
	CommandCost ret = Command<Tcmd>::Do(DoCommandFlag::Execute, args...);
	cur_company.Restore();
	if (ret.Failed()) {
		IConsolePrint(CC_ERROR, "Failed: {}", GetString(ret.GetErrorMessage()));
	} else {
		IConsolePrint(CC_INFO, "Done, cost {}.", ret.GetCost());
	}
}

/**
 * For tests: build all kinds of elevated construction on a free flat square, compare the test run with the execution
 * and check the result; everything is cleared afterwards. Prints one line per check.
 */
static void RunElevatedSelfTest()
{
	static constexpr int SIZE = 16;
	const RailType mono = GetRailTypeByLabel(RAILTYPE_LABEL_MONO);
	const DoCommandFlags test{DoCommandFlag::Auto, DoCommandFlag::NoWater};
	const DoCommandFlags exec{DoCommandFlag::Auto, DoCommandFlag::NoWater, DoCommandFlag::Execute};
	Backup<CompanyID> cur_company(_current_company, GetConsoleCompany(), FILE_LINE);

	TileIndex origin = INVALID_TILE;
	for (TileIndex t(0); t < Map::Size() && origin == INVALID_TILE; t++) {
		if (TileX(t) < 4 || TileY(t) < 4 || TileX(t) + SIZE + 4 >= Map::MaxX() || TileY(t) + SIZE + 4 >= Map::MaxY()) continue;
		bool good = true;
		for (TileIndex a : TileArea(t, SIZE, SIZE)) {
			good = (IsTileType(a, TileType::Clear) || IsTileType(a, TileType::Trees)) && GetTileSlope(a) == SLOPE_FLAT && GetTileZ(a) == GetTileZ(t) && !IsBridgeAbove(a);
			if (!good) break;
		}
		if (good) origin = t;
	}
	if (origin == INVALID_TILE) {
		IConsolePrint(CC_ERROR, "No free flat square.");
		cur_company.Restore();
		return;
	}

	uint passed = 0;
	uint failed = 0;
	auto at = [&](int x, int y) { return TileXY(TileX(origin) + x, TileY(origin) + y); };
	auto check = [&](std::string_view name, bool ok) {
		(ok ? passed : failed)++;
		IConsolePrint(ok ? CC_INFO : CC_ERROR, "{}: {}", ok ? "ok" : "FAIL", name);
	};
	/* Run as test, then for real: both agree on success and price. */
	auto run = [&](std::string_view name, bool expected, auto &&command) {
		CommandCost a = command(test);
		if (a.Failed()) {
			if (expected) IConsolePrint(CC_ERROR, "  {}: {}", name, GetString(a.GetErrorMessage()));
			check(name, !expected);
			return;
		}
		CommandCost b = command(exec);
		UpdateSignalsInBuffer();
		if (b.Failed()) IConsolePrint(CC_ERROR, "  {} (executed): {}", name, GetString(b.GetErrorMessage()));
		if (b.Succeeded() && a.GetCost() != b.GetCost()) IConsolePrint(CC_ERROR, "  {}: test {} but executed {}", name, a.GetCost(), b.GetCost());
		check(name, expected && b.Succeeded() && a.GetCost() == b.GetCost());
	};
	auto clear = [&]() {
		for (TileIndex t : TileArea(origin, SIZE, SIZE)) {
			if (!IsTileType(t, TileType::Clear)) Command<Commands::LandscapeClear>::Do(DoCommandFlag::Execute, t);
			UpdateSignalsInBuffer();
		}
		bool clean = true;
		for (TileIndex t : TileArea(origin, SIZE, SIZE)) clean &= IsTileType(t, TileType::Clear) && !IsBridgeAbove(t);
		check("  cleared", clean);
	};
	auto track = [&](TileIndex a, TileIndex b, uint8_t level, Track piece, bool remove = false) {
		return [=](DoCommandFlags flags) { return Command<Commands::MetroBuildElevatedTrack>::Do(flags, b, a, level, mono, piece, remove); };
	};
	auto rail = [&](TileIndex a, TileIndex b, Track piece) {
		return [=](DoCommandFlags flags) { return Command<Commands::BuildRailLong>::Do(flags, b, a, mono, piece, BuildRailTrackFlags{}, false); };
	};
	auto road = [&](TileIndex a, TileIndex b, Axis axis) {
		return [=](DoCommandFlags flags) { return Command<Commands::BuildRoadLong>::Do(flags, b, a, ROADTYPE_ROAD, axis, DRD_NONE, false, false, false); };
	};
	auto ramp = [&](TileIndex low, uint8_t level, DiagDirection up) {
		return [=](DoCommandFlags flags) { return Command<Commands::MetroBuildElevatedRamp>::Do(flags, low, level, mono, up); };
	};
	/* The track of both tiles meets at their common edge at the same height. */
	auto joined = [&](TileIndex a, TileIndex b) {
		DiagDirection dir = DiagdirBetweenTiles(a, b);
		return GetRailTrackBitsAtEdge(a, dir) != TRACK_BIT_NONE && GetRailTrackBitsAtEdge(b, ReverseDiagDir(dir)) != TRACK_BIT_NONE &&
				SameHeight(GetEdgePixelZ(a, dir), GetEdgePixelZ(b, ReverseDiagDir(dir)));
	};
	auto is_span = [&](TileIndex a, TileIndex b) { return IsBridgeTile(a) && GetOtherTunnelBridgeEnd(a) == b && IsMetroElevatedTile(a) && IsMetroElevatedTile(b); };

	for (uint8_t level = METRO_ELEVATED_MIN_LEVEL; level <= METRO_ELEVATED_MAX_LEVEL; level++) {
		for (bool along_x : {true, false}) {
			/* Coordinates along and across the line. */
			auto p = [&](int along, int across) { return along_x ? at(along, across) : at(across, along); };
			const Track straight = along_x ? TRACK_X : TRACK_Y;
			const Track across = along_x ? TRACK_Y : TRACK_X;
			const Axis across_axis = along_x ? Axis::Y : Axis::X;
			const DiagDirection forward = along_x ? DiagDirection::SW : DiagDirection::SE;
			IConsolePrint(CC_DEFAULT, "--- level {}, along {}", level, along_x ? "x" : "y");

			run("line", true, track(p(1, 5), p(9, 5), level, straight));
			check("  its level", GetMetroElevation(p(1, 5)) == level && GetMetroElevation(p(9, 5)) == level && joined(p(4, 5), p(5, 5)));
			run("the same again", false, track(p(1, 5), p(9, 5), level, straight));
			run("longer", true, track(p(5, 5), p(12, 5), level, straight));
			run("ground track across", true, rail(p(4, 1), p(4, 9), across));
			check("  span over it", is_span(p(3, 5), p(5, 5)) && IsPlainRailTile(p(4, 5)) && !IsMetroElevatedTile(p(4, 5)) && joined(p(4, 4), p(4, 5)));
			run("a second beside it", true, rail(p(5, 1), p(5, 9), across));
			check("  one span over both", is_span(p(3, 5), p(6, 5)));
			run("a road beside the span", true, road(p(7, 1), p(7, 9), across_axis));
			check("  one span over all", is_span(p(3, 5), p(8, 5)));
			run("a road further on", true, road(p(10, 1), p(10, 9), across_axis));
			check("  its own span", is_span(p(9, 5), p(11, 5)) && is_span(p(3, 5), p(8, 5)));
			run("track along under the line", false, rail(p(1, 5), p(2, 5), straight));
			run("remove all", true, track(p(1, 5), p(12, 5), level, straight, true));
			check("  the ground stays", IsPlainRailTile(p(4, 5)) && IsTileType(p(7, 5), TileType::Road) && IsTileType(p(9, 5), TileType::Clear) && !IsBridgeAbove(p(4, 5)));
			run("line over track and roads", true, track(p(12, 5), p(1, 5), level, straight));
			check("  spans", is_span(p(3, 5), p(8, 5)) && is_span(p(9, 5), p(11, 5)));
			clear();

			run("left part", true, track(p(1, 5), p(4, 5), level, straight));
			run("right part", true, track(p(6, 5), p(9, 5), level, straight));
			run("gap of one tile", true, track(p(5, 5), p(5, 5), level, straight));
			check("  joined", joined(p(4, 5), p(5, 5)) && joined(p(5, 5), p(6, 5)));
			run("remove one piece", true, track(p(5, 5), p(5, 5), level, straight, true));
			run("road in the gap", true, road(p(5, 1), p(5, 9), across_axis));
			run("gap over the road", true, track(p(5, 5), p(5, 5), level, straight));
			check("  span", is_span(p(4, 5), p(6, 5)));
			clear();

			run("line for a junction", true, track(p(2, 5), p(10, 5), level, straight));
			run("elevated line across", true, track(p(6, 1), p(6, 10), level, across));
			check("  crossing", GetTrackBits(p(6, 5)) == TRACK_BIT_CROSS && GetMetroElevation(p(6, 5)) == level);
			run("ground track under a junction", false, rail(p(6, 5), p(6, 5), across));
			run("other height into it", false, track(p(11, 5), p(12, 5), level == 2 ? 3 : 2, straight));
			run("ground track into its end", false, rail(p(11, 5), p(11, 5), straight));
			clear();

			run("line for ramps", true, track(p(5, 5), p(8, 5), level, straight));
			run("ramp at its start", true, ramp(p(5 - level, 5), level, forward));
			run("ramp at its end", true, ramp(p(8 + level, 5), level, ReverseDiagDir(forward)));
			check("  joined", joined(p(4, 5), p(5, 5)) && joined(p(8, 5), p(9, 5)) && joined(p(3, 5), p(4, 5)));
			run("ground track to the ramp", true, rail(p(4 - level, 5), p(4 - level, 5), straight));
			check("  joined", joined(p(4 - level, 5), p(5 - level, 5)));
			run("ramp the wrong way", false, ramp(p(8 + 2 * level, 5), level, ReverseDiagDir(forward)));
			run("track on a ramp", false, rail(p(4, 5), p(4, 5), across));
			run("remove with ramps", true, track(p(5 - level, 5), p(8 + level, 5), level, straight, true));
			clear();
			run("ground line", true, rail(p(1, 5), p(1 + level, 5), straight));
			run("ramp out of ground track", true, ramp(p(2, 5), level, forward));
			check("  joined", joined(p(1, 5), p(2, 5)) && IsMetroRamp(p(1 + level, 5)));
			clear();

			auto station = [&](TileIndex t, uint8_t tracks, uint8_t length) {
				return [=](DoCommandFlags flags) { return Command<Commands::MetroBuildElevatedStation>::Do(flags, t, level, mono, OtherAxis(across_axis), tracks, length, STAT_CLASS_DFLT, 0, NEW_STATION, false); };
			};
			run("station", true, station(p(3, 5), 2, 4));
			check("  its level", GetMetroElevation(p(3, 5)) == level && GetMetroElevation(p(6, 6)) == level);
			run("track to it", true, track(p(7, 5), p(10, 5), level, straight));
			check("  joined", joined(p(6, 5), p(7, 5)));
			run("ground track to it", false, rail(p(7, 6), p(7, 6), straight));
			run("remove a platform, keep the track", true, [&](DoCommandFlags flags) { return Command<Commands::RemoveFromRailStation>::Do(flags, p(3, 6), p(6, 6), true); });
			check("  track stays up", IsPlainRailTile(p(4, 6)) && GetMetroElevation(p(4, 6)) == level);
			run("waypoint", true, [&](DoCommandFlags flags) { return Command<Commands::BuildRailWaypoint>::Do(flags, p(8, 5), OtherAxis(across_axis), 1, 1, STAT_CLASS_WAYP, 0, NEW_STATION, false); });
			check("  stays up", GetMetroElevation(p(8, 5)) == level && joined(p(7, 5), p(8, 5)) && joined(p(8, 5), p(9, 5)));
			run("depot", true, [&](DoCommandFlags flags) { return Command<Commands::MetroBuildElevatedDepot>::Do(flags, p(11, 5), level, mono, ReverseDiagDir(forward)); });
			check("  joined", GetMetroElevation(p(11, 5)) == level && joined(p(10, 5), p(11, 5)));
			run("signal", true, [&](DoCommandFlags flags) { return Command<Commands::BuildSignal>::Do(flags, p(9, 5), straight, SignalType::PathOneWay, SignalVariant::Electric, 0, 0, BuildSignalFlags::None, SCG_CURRENT_GROUP, 0, 0); });
			run("ground track under a signal", false, rail(p(9, 5), p(9, 5), across));
			run("ground depot on elevated track", false, [&](DoCommandFlags flags) { return Command<Commands::BuildRailDepot>::Do(flags, p(10, 5), mono, forward); });
			clear();

			run("ground stretch", true, rail(p(1, 5), p(12, 5), straight));
			run("raise its middle", true, [&](DoCommandFlags flags) { return Command<Commands::MetroElevateLine>::Do(flags, p(10, 5), p(3, 5), level); });
			check("  with ramps", IsMetroRamp(p(3, 5)) && GetMetroElevation(p(6, 5)) == level && joined(p(2, 5), p(3, 5)) && joined(p(10, 5), p(11, 5)));
			run("lower it", true, [&](DoCommandFlags flags) { return Command<Commands::MetroElevateRail>::Do(flags, p(12, 5), p(1, 5), 0); });
			check("  on the ground", !IsMetroElevatedTile(p(3, 5)) && !IsMetroElevatedTile(p(6, 5)));
			clear();

			for (int i : {1, 2, 4, 6, 7}) Command<Commands::BuildRoadLong>::Do(exec, p(i, 5), p(i, 4), ROADTYPE_ROAD, across_axis, DRD_NONE, false, false, false);
			run("from an obstacle to an obstacle", true, track(p(1, 5), p(7, 5), level, straight));
			check("  span between single free tiles", is_span(p(3, 5), p(5, 5)) && IsTileType(p(2, 5), TileType::Road) && IsTileType(p(6, 5), TileType::Road));
			run("on the road only", false, track(p(6, 5), p(7, 5), level, straight));
			clear();

			for (int i = 2; i <= 12; i++) Command<Commands::BuildRoadLong>::Do(exec, p(i, 5), p(i, 4), ROADTYPE_ROAD, across_axis, DRD_NONE, false, false, false);
			run("over eleven tiles", true, track(p(0, 5), p(14, 5), level, straight));
			check("  stops before them", GetMetroElevation(p(1, 5)) == level && !IsBridgeTile(p(1, 5)) && !IsMetroElevatedTile(p(13, 5)));
			clear();
		}
		for (Track piece : {TRACK_UPPER, TRACK_LOWER, TRACK_LEFT, TRACK_RIGHT}) {
			const bool horizontal = piece == TRACK_UPPER || piece == TRACK_LOWER;
			TileIndex a = horizontal ? at(3, 10) : at(3, 3);
			TileIndex b = horizontal ? at(9, 4) : at(9, 9);
			run("diagonal", true, track(a, b, level, piece));
			check("  its level", GetMetroElevation(a) == level && GetMetroElevation(b) == level);
			run("remove it", true, track(a, b, level, piece, true));
			clear();
		}
	}
	cur_company.Restore();
	IConsolePrint(failed == 0 ? CC_INFO : CC_ERROR, "Elevated self test: {} passed, {} failed.", passed, failed);
}

bool ConMetroElevated(std::span<std::string_view> argv)
{
	if (argv.size() < 2) {
		IConsolePrint(CC_HELP, "Metro mod elevated monorail. Usage: metro_elevated info <x> <y> | raise <x1> <y1> <x2> <y2> <level 0/2/3> | build <x1> <y1> <x2> <y2> <level> | ramp <x low> <y low> <x high> <y high> <level> | line <x1> <y1> <x2> <y2> <level> | span <x1> <y1> <x2> <y2> <level> | trains | selftest | testline <x> <y> | testspan <town> | window");
		return true;
	}
	std::string_view cmd = argv[1];
	if (cmd == "testline" && argv.size() > 3) {
		/*
		 * For tests: a monorail line of 34 tiles going +x from a free row at or south of (x, y):
		 * depot, ground x..x+2, ramp up x+3..x+4, raised x+5..x+8, span heads x+9 and x+16 (6 tiles between),
		 * raised x+17..x+20, ramp down x+21..x+22, ground to x+33, and a running monorail engine.
		 */
		auto start = ParseConsoleTile(argv[2], argv[3]);
		if (!start.has_value() || TileX(*start) < 2 || TileX(*start) + 36 >= Map::SizeX()) return false;
		RailType rt = GetRailTypeByLabel(RAILTYPE_LABEL_MONO);
		const Engine *engine = nullptr;
		for (const Engine *e : Engine::IterateType(VehicleType::Train)) {
			if (!IsEngineBuildable(e->index, VehicleType::Train, GetConsoleCompany()) || e->VehInfo<RailVehicleInfo>().power == 0) continue;
			if (e->VehInfo<RailVehicleInfo>().railtypes.Test(rt)) {
				engine = e;
				break;
			}
		}
		if (rt == INVALID_RAILTYPE || engine == nullptr || !HasRailTypeAvail(GetConsoleCompany(), rt)) {
			IConsolePrint(CC_ERROR, "No monorail or monorail engine available this year (rail type {}, engine {}, company {}).", rt, engine != nullptr, GetConsoleCompany());
			return true;
		}
		uint x = TileX(*start);
		DoCommandFlags exec{DoCommandFlag::Execute, DoCommandFlag::Bankrupt};
		DoCommandFlags test{DoCommandFlag::Bankrupt};
		Backup<CompanyID> cur_company(_current_company, GetConsoleCompany(), FILE_LINE);
		/* A free row: flat and level everywhere the line is raised, and room for the track. */
		uint y = TileY(*start);
		bool found = false;
		for (uint row = 0; row < Map::SizeY() - 2 && !found; row++) {
			y = 1 + (TileY(*start) + row) % (Map::SizeY() - 2);
			for (x = 2; x + 36 < Map::SizeX() && !found; x += 4) {
				bool flat = true;
				for (uint i = 3; i <= 33 && flat; i++) {
					flat = GetTileSlope(TileXY(x + i, y)) == SLOPE_FLAT && GetTileZ(TileXY(x + i, y)) == GetTileZ(TileXY(x + 3, y));
				}
				if (!flat) continue;
				if (Command<Commands::BuildRailLong>::Do(test, TileXY(x + 33, y), TileXY(x, y), rt, TRACK_X, BuildRailTrackFlags{}, true).Failed()) continue;
				if (Command<Commands::BuildRailDepot>::Do(test, TileXY(x - 1, y), rt, DiagDirection::SW).Failed()) continue;
				found = true;
			}
		}
		if (found) x -= 4;
		auto step = [&](const char *what, CommandCost ret) {
			if (ret.Failed()) IConsolePrint(CC_ERROR, "{}: {}", what, GetString(ret.GetErrorMessage()));
			return ret.Succeeded();
		};
		bool ok = found;
		if (!found) IConsolePrint(CC_ERROR, "No free flat row.");
		auto t = [&](uint dx) { return TileXY(x + dx, y); };
		if (ok) ok = step("track west", Command<Commands::BuildRailLong>::Do(exec, t(8), t(0), rt, TRACK_X, BuildRailTrackFlags{}, true));
		if (ok) ok = step("track east", Command<Commands::BuildRailLong>::Do(exec, t(33), t(17), rt, TRACK_X, BuildRailTrackFlags{}, true));
		if (ok) ok = step("depot", Command<Commands::BuildRailDepot>::Do(exec, TileXY(x - 1, y), rt, DiagDirection::SW));
		if (ok) ok = step("raise west", Command<Commands::MetroElevateLine>::Do(exec, t(8), t(3), static_cast<uint8_t>(METRO_ELEVATED_MIN_LEVEL)));
		if (ok) ok = step("raise east", Command<Commands::MetroElevateLine>::Do(exec, t(22), t(17), static_cast<uint8_t>(METRO_ELEVATED_MIN_LEVEL)));
		if (ok) ok = step("span", Command<Commands::MetroBuildElevatedSpan>::Do(exec, t(16), t(9), static_cast<uint8_t>(METRO_ELEVATED_MIN_LEVEL), rt));
		/* An elevated station at the dead end: platforms x+29..x+31, raised with a ramp from x+24. */
		if (ok) ok = step("station", Command<Commands::BuildRailStation>::Do(exec, t(29), rt, Axis::X, 1, 3, STAT_CLASS_DFLT, 0, StationID::Invalid(), false));
		if (ok) ok = step("raise station", Command<Commands::MetroElevateLine>::Do(exec, t(33), t(24), static_cast<uint8_t>(METRO_ELEVATED_MIN_LEVEL)));
		std::optional<VehicleID> vehicle;
		if (ok) {
			CommandCost ret = Command<Commands::BuildVehicle>::Do(DoCommandFlag::Execute, TileXY(x - 1, y), engine->index, true, INVALID_CARGO, ClientID::Invalid);
			ok = step("engine", ret);
			vehicle = ret.GetResultData<VehicleID>();
		}
		if (ok && vehicle.has_value()) ok = step("start", Command<Commands::StartStopVehicle>::Do(DoCommandFlag::Execute, *vehicle, false));
		cur_company.Restore();
		if (ok) {
			IConsolePrint(CC_INFO, "Elevated test line at y {} from x {}; train {}.", y, x, vehicle.value_or(VehicleID::Invalid()));
			ScrollMainWindowToTile(t(12), true);
		}
		return true;
	}
	if (cmd == "testspan" && argv.size() > 2) {
		/* For tests: find two free flat tiles in the town with low houses between them and build a span over them. */
		auto id = ParseInteger<uint>(argv[2]);
		const Town *town = id.has_value() ? Town::GetIfValid(*id) : nullptr;
		if (town == nullptr) return false;
		RailType rt = GetRailTypeByLabel(RAILTYPE_LABEL_MONO);
		Backup<CompanyID> cur_company(_current_company, GetConsoleCompany(), FILE_LINE);
		DoCommandFlags test{DoCommandFlag::Bankrupt};
		bool done = false;
		for (TileIndex a : SpiralTileSequence(town->xy, 25)) {
			if (done) break;
			if (!IsTileType(a, TileType::Clear) || GetTileSlope(a) != SLOPE_FLAT) continue;
			for (DiagDirection d : {DiagDirection::SW, DiagDirection::SE}) {
				if (done) break;
				uint houses = 0;
				TileIndex m = a;
				for (uint len = 1; len <= METRO_ELEVATED_MAX_SPAN + 1; len++) {
					m = TileAddByDiagDir(m, d);
					if (!IsValidTile(m)) break;
					if (IsTileType(m, TileType::House)) {
						houses++;
						continue;
					}
					if (houses == 0 || !IsTileType(m, TileType::Clear) || GetTileSlope(m) != SLOPE_FLAT || GetTileZ(m) != GetTileZ(a)) {
						if (!IsTileType(m, TileType::Road)) break;
						continue;
					}
					CommandCost ret = Command<Commands::MetroBuildElevatedSpan>::Do(test, m, a, static_cast<uint8_t>(METRO_ELEVATED_MIN_LEVEL), rt);
					if (ret.Failed()) {
						IConsolePrint(CC_DEFAULT, "span ({}, {})..({}, {}) over {} houses: {}", TileX(a), TileY(a), TileX(m), TileY(m), houses, GetString(ret.GetErrorMessage()));
						break;
					}
					ret = Command<Commands::MetroBuildElevatedSpan>::Do(DoCommandFlags{DoCommandFlag::Execute, DoCommandFlag::Bankrupt}, m, a, static_cast<uint8_t>(METRO_ELEVATED_MIN_LEVEL), rt);
					IConsolePrint(CC_INFO, "span ({}, {})..({}, {}) over {} houses: {}", TileX(a), TileY(a), TileX(m), TileY(m), houses, ret.Succeeded() ? "built" : GetString(ret.GetErrorMessage()));
					if (ret.Succeeded()) {
						ScrollMainWindowToTile(a, true);
						done = true;
					}
					break;
				}
			}
		}
		cur_company.Restore();
		if (!done) IConsolePrint(CC_ERROR, "No span built.");
		return true;
	}
	if (cmd == "selftest") {
		RunElevatedSelfTest();
		return true;
	}
	if (cmd == "trains") {
		for (const Train *v : Train::Iterate()) {
			if (!v->IsFrontEngine()) continue;
			IConsolePrint(CC_DEFAULT, "train {} at ({}, {}) z {} ground z {} speed {}", v->index, TileX(v->tile), TileY(v->tile), v->z_pos, GetTilePixelZ(v->tile), v->cur_speed);
		}
		return true;
	}
	if (cmd == "window") {
		RailType mono = GetRailTypeByLabel(RAILTYPE_LABEL_MONO);
		ShowMetroElevatedToolbar(mono);
		return true;
	}
	if (cmd == "info" && argv.size() > 3) {
		auto t = ParseConsoleTile(argv[2], argv[3]);
		if (!t.has_value()) return false;
		TileIndex tile = *t;
		IConsolePrint(CC_DEFAULT, "level {}, ramp {} (up {}), track z at centre {}, ground z {}", GetMetroElevation(tile), IsMetroRamp(tile) ? "yes" : "no",
				IsMetroRamp(tile) ? static_cast<int>(to_underlying(GetMetroRampUpDir(tile))) : -1,
				GetSlopePixelZ(TileX(tile) * TILE_SIZE + 8, TileY(tile) * TILE_SIZE + 8, true), GetTilePixelZ(tile));
		if (IsBridgeTile(tile)) IConsolePrint(CC_DEFAULT, "bridge height {}", GetBridgeHeight(tile));
		return true;
	}
	if (argv.size() < 6) return false;
	auto a = ParseConsoleTile(argv[2], argv[3]);
	auto b = ParseConsoleTile(argv[4], argv[5]);
	if (!a.has_value() || !b.has_value()) return false;
	if (cmd == "raise" && argv.size() > 6) {
		ConsoleCommand<Commands::MetroElevateRail>(*b, *a, static_cast<uint8_t>(ParseInteger<uint>(argv[6]).value_or(0)));
		return true;
	}
	if (cmd == "build" && argv.size() > 6) {
		ConsoleCommand<Commands::MetroBuildElevatedTrack>(*b, *a, static_cast<uint8_t>(ParseInteger<uint>(argv[6]).value_or(0)), GetRailTypeByLabel(RAILTYPE_LABEL_MONO), TileY(*a) == TileY(*b) ? TRACK_X : TRACK_Y, false);
		return true;
	}
	if (cmd == "ramp" && argv.size() > 6) {
		/* From the first tile towards the second. */
		ConsoleCommand<Commands::MetroBuildElevatedRamp>(*a, static_cast<uint8_t>(ParseInteger<uint>(argv[6]).value_or(0)), GetRailTypeByLabel(RAILTYPE_LABEL_MONO), DiagdirBetweenTiles(*a, *b));
		return true;
	}
	if (cmd == "line" && argv.size() > 6) {
		ConsoleCommand<Commands::MetroElevateLine>(*b, *a, static_cast<uint8_t>(ParseInteger<uint>(argv[6]).value_or(0)));
		return true;
	}
	if (cmd == "span" && argv.size() > 6) {
		ConsoleCommand<Commands::MetroBuildElevatedSpan>(*b, *a, static_cast<uint8_t>(ParseInteger<uint>(argv[6]).value_or(0)), GetRailTypeByLabel(RAILTYPE_LABEL_MONO));
		return true;
	}
	return false;
}
