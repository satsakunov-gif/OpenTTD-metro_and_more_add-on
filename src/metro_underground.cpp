/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/**
 * @file metro_underground.cpp Metro mod: underground layers -1..-3, their track and the entrances (stage 8, step 1).
 *
 * Layer -1 opens in 1960 and lies only under open land, roads and small houses; layer -2 opens halfway between the
 * electrified rail and the monorail (at least 5 years after -1) and lies under any building but not under water;
 * layer -3 opens halfway between the monorail and the maglev and lies everywhere, rivers included. The years of the
 * rail types are those of their first engines in this climate. Trains, inclines, stations and depots come in the
 * next steps; for now the track is built, removed, saved and shown on a chosen layer.
 * Step 2: the view "surface / underground" (Ctrl+U, layer Ctrl+Shift+U): the surface is translucent and dimmed,
 * the chosen layer bright on dark tunnel ground, the others faded.
 * Step 3: inclines of 2-3 straight tiles from a layer to the next deeper one; layers cross freely, track on one
 * layer meets on a tile as a switch.
 */

#include "stdafx.h"
#include "metro_heatmap.h"
#include "metro_malls_cmd.h"
#include "metro_malls.h"
#include "metro_stations.h"
#include "train_cmd.h"
#include "metro_trains.h"
#include "depot_func.h"
#include "metro_underground.h"
#include "metro_level_tools.h"
#include "metro_dispatcher.h"
#include "metro_sprites.h"
#include "metro_underground_cmd.h"
#include "metro_overlay.h"
#include "station_cmd.h"
#include "newgrf_station.h"
#include "station_base.h"
#include "bitmap_type.h"
#include "tile_cmd.h"
#include "town.h"
#include "rail_cmd.h"
#include "engine_base.h"
#include "engine_func.h"
#include "train.h"
#include "vehicle_cmd.h"
#include "tile_track_func.h"
#include "command_func.h"
#include "company_base.h"
#include "company_func.h"
#include "console_func.h"
#include "console_type.h"
#include "date_func.h"
#include "economy_func.h"
#include "effectvehicle_base.h"
#include "effectvehicle_func.h"
#include "engine_base.h"
#include "gfx_func.h"
#include "gui.h"
#include "house.h"
#include "landscape.h"
#include "landscape_cmd.h"
#include "object.h"
#include "object_base.h"
#include "object_map.h"
#include "rail.h"
#include "toolbar_gui.h"
#include "station_gui.h"
#include "widgets/rail_widget.h"
#include "station_map.h"
#include "tunnelbridge_map.h"
#include "road_map.h"
#include "slope_func.h"
#include "sprite.h"
#include "strings_func.h"
#include "tile_cmd.h"
#include "tilehighlight_func.h"
#include "town.h"
#include "town_map.h"
#include "transparency.h"
#include "track_func.h"
#include "viewport_func.h"
#include "water_map.h"
#include "window_func.h"
#include "window_gui.h"
#include "core/backup_type.hpp"
#include "core/string_consumer.hpp"
#include "table/strings.h"
#include "table/sprites.h"
#include "table/metro_underground_tables.h"

#include <set>

#include "safeguards.h"

std::map<uint64_t, MetroUndergroundTile> _metro_underground;
bool _metro_underground_view = false;
uint8_t _metro_underground_view_layer = 1;
static bool _metro_show_blocked = false; ///< Tiles where the layer of the view cannot pass are painted blue.
TransparencyOptions _metro_view_transparency; ///< Extra transparency while the underground view is on (the player's settings stay untouched).

/** Height of the effects under the ground, which mark them; the surface has no heights below 0. */
static constexpr int METRO_UNDERGROUND_EFFECT_Z = -1;

static void SetUndergroundView(bool underground);

void MetroUndergroundReset()
{
	_metro_underground.clear();
	MetroOverlayReset();
	MetroStationsReset();
	SetUndergroundView(false);
	_metro_underground_view_layer = 1;
}

const MetroUndergroundTile *GetMetroUndergroundTile(TileIndex tile, uint layer)
{
	auto it = _metro_underground.find(MetroUndergroundKey(tile, layer));
	return it == _metro_underground.end() ? nullptr : &it->second;
}

bool IsMetroEntranceObject(ObjectType type)
{
	return type == OBJECT_METRO_ENTRANCE;
}

/* ---------------------------------------------------------------------------------------------- */
/* Layers                                                                                         */
/* ---------------------------------------------------------------------------------------------- */

/** Year of the first engine (not wagon) for the rail type in this climate, or @p fallback. */
static int32_t GetRailTypeFirstYear(RailTypeLabel label, int32_t fallback)
{
	RailType rt = GetRailTypeByLabel(label, false);
	if (rt == INVALID_RAILTYPE) return fallback;
	CalTime::Date first = CalTime::MAX_DATE;
	for (const Engine *e : Engine::IterateType(VehicleType::Train)) {
		if (!e->info.climates.Test(_settings_game.game_creation.landscape)) continue;
		const RailVehicleInfo &rvi = e->VehInfo<RailVehicleInfo>();
		if (!rvi.railtypes.Test(rt) || rvi.railveh_type == RailVehicleType::Wagon || rvi.power == 0) continue; // Engines only: wagons come long before.
		first = std::min(first, e->info.base_intro);
	}
	if (first == CalTime::MAX_DATE) return fallback;
	return CalTime::ConvertDateToYMD(first).year.base();
}

/** Year the layer (1..3) opens. */
static_assert(METRO_UNDERGROUND_LAYERS == METRO_LAYER_COUNT);

/** Name of an underground layer (1..3). */
StringID GetMetroLayerName(uint layer)
{
	return _metro_layer_specs[layer - 1].name;
}

int32_t GetMetroLayerYear(uint layer)
{
	int32_t electric = GetRailTypeFirstYear(RAILTYPE_LABEL_ELECTRIC, METRO_FALLBACK_ELECTRIC_YEAR);
	int32_t monorail = GetRailTypeFirstYear(RAILTYPE_LABEL_MONO, METRO_FALLBACK_MONORAIL_YEAR);
	int32_t maglev = GetRailTypeFirstYear(RAILTYPE_LABEL_MAGLEV, METRO_FALLBACK_MAGLEV_YEAR);
	switch (layer) {
		case 1: return METRO_LAYER_1_YEAR;
		case 2: return std::max((electric + monorail) / 2, METRO_LAYER_1_YEAR + METRO_LAYER_2_MIN_GAP);
		case 3: return std::max((monorail + maglev) / 2, METRO_LAYER_1_YEAR + METRO_LAYER_2_MIN_GAP);
		default: return INT32_MAX;
	}
}

/** Rail type of the metro track of a layer. */
RailType GetMetroLayerRailType(uint layer)
{
	switch (layer) {
		case 1: return RAILTYPE_METRO_1;
		case 2: return RAILTYPE_METRO_2;
		case 3: return RAILTYPE_METRO_3;
		default: return RAILTYPE_METRO_X;
	}
}

bool IsMetroLayerAvailable(uint layer)
{
	return layer >= 1 && layer <= METRO_LAYER_COUNT && CalTime::CurYear().base() >= GetMetroLayerYear(layer);
}

/** A small house: 1x1 and few residents. */
static bool IsSmallHouse(TileIndex tile)
{
	const HouseSpec *hs = HouseSpec::Get(GetHouseType(tile));
	return hs->building_flags.Test(BuildingFlag::Size1x1) && hs->population <= METRO_SMALL_HOUSE_POPULATION;
}

/** Whether the layer may lie under the surface tile. */
CommandCost MetroCheckUndergroundSurface(TileIndex tile, uint layer)
{
	if (TileX(tile) == 0 || TileY(tile) == 0 || TileX(tile) >= Map::MaxX() || TileY(tile) >= Map::MaxY()) return CommandCost(STR_ERROR_TOO_CLOSE_TO_EDGE_OF_MAP);
	switch (layer) {
		case 1:
			switch (GetTileType(tile)) {
				case TileType::Clear:
				case TileType::Trees:
					return CommandCost();
				case TileType::Road:
					if (IsNormalRoadTile(tile)) return CommandCost();
					break;
				case TileType::House:
					if (IsSmallHouse(tile)) return CommandCost();
					break;
				default:
					break;
			}
			return CommandCost(STR_METRO_UNDERGROUND_ERR_LAYER_1_SURFACE);

		case 2:
			if (IsTileType(tile, TileType::Water) || (HasTileWaterClass(tile) && IsTileOnWater(tile))) return CommandCost(STR_METRO_UNDERGROUND_ERR_LAYER_2_WATER);
			[[fallthrough]];

		case 3:
			/* The trains of both worlds use the same map while they run: no metro under surface track. */
			if (IsTileType(tile, TileType::Railway) || (IsTileType(tile, TileType::Station) && HasStationRail(tile)) ||
					(IsTileType(tile, TileType::TunnelBridge) && GetTunnelBridgeTransportType(tile) == TransportType::Rail) || IsLevelCrossingTile(tile)) {
				return CommandCost(STR_METRO_UNDERGROUND_ERR_UNDER_RAIL);
			}
			return CommandCost();

		default:
			return CMD_ERROR;
	}
}

/** Track of the other layers on the tile, and whether one of them has a depot there. */
static uint8_t GetOtherLayersTracks(TileIndex tile, uint layer, bool &depot)
{
	uint8_t bits = 0;
	depot = false;
	for (uint l = 1; l <= METRO_LAYER_COUNT; l++) {
		if (l == layer) continue;
		const MetroUndergroundTile *ut = GetMetroUndergroundTile(tile, l);
		if (ut == nullptr) continue;
		bits |= ut->tracks;
		depot |= ut->depot != 0;
	}
	return bits;
}

/** Track of different layers may share a tile only crossing at right angles (one along X, the other along Y). */
static CommandCost CheckOtherLayers(TileIndex tile, uint layer, uint8_t bits)
{
	bool depot;
	uint8_t others = GetOtherLayersTracks(tile, layer, depot);
	if (depot || MetroOverlayIsDepot(tile)) return CommandCost(STR_METRO_UNDERGROUND_ERR_OTHER_LAYER);
	if (others == 0) return CommandCost();
	bool crossing = (bits == TRACK_BIT_X && others == TRACK_BIT_Y) || (bits == TRACK_BIT_Y && others == TRACK_BIT_X);
	return crossing ? CommandCost() : CommandCost(STR_METRO_UNDERGROUND_ERR_OTHER_LAYER);
}

/** Whether the tile is a transformer (layer -1); @p dir gets the direction to its surface track. */
bool GetMetroTransformerDir(TileIndex tile, DiagDirection &dir)
{
	const MetroUndergroundTile *ut = GetMetroUndergroundTile(tile, 1);
	if (ut == nullptr || ut->depot < METRO_UNDERGROUND_TRANSFORMER || ut->depot > METRO_UNDERGROUND_TRANSFORMER + 3) return false;
	dir = static_cast<DiagDirection>(ut->depot - METRO_UNDERGROUND_TRANSFORMER);
	return true;
}

/** Trains slow down on a transformer and on inclines. */
bool IsMetroSlowTile(TileIndex tile)
{
	DiagDirection dir;
	if (GetMetroTransformerDir(tile, dir)) return true;
	for (uint l = 1; l < METRO_LAYER_COUNT; l++) {
		const MetroUndergroundTile *ut = GetMetroUndergroundTile(tile, l);
		if (ut != nullptr && ut->IsIncline()) return true;
	}
	return false;
}

/** Speed limit of a train with its engine on a transformer or an incline. */
int MetroAdjustTrainSpeed(const Train *t, int max_speed)
{
	max_speed = MetroDispatchAdjustSpeed(t, max_speed); // Metro mod: the dispatcher's target speed (stage 9).
	if (_metro_underground.empty() || !IsMetroOverlayTile(t->tile) || !IsMetroSlowTile(t->tile)) return max_speed;
	return std::min<int>(max_speed, METRO_INCLINE_SPEED_KMH);
}

/** Underground track @p bits on @p tile must not meet track of the surface on a neighbour tile. */
static CommandCost CheckSurfaceJoin(TileIndex tile, uint8_t bits)
{
	for (DiagDirection dir : EnumRange(DiagDirection::End)) {
		if ((static_cast<TrackBits>(bits) & DiagdirReachesTracks(ReverseDiagDir(dir))) == TRACK_BIT_NONE) continue;
		TileIndex next = TileAddByDiagDir(tile, dir);
		if (!IsValidTile(next) || IsMetroOverlayTile(next)) continue;
		TrackBits there = TrackdirBitsToTrackBits(GetTileTrackStatus(next, TransportType::Rail, 0).trackdirs);
		if ((there & DiagdirReachesTracks(dir)) != TRACK_BIT_NONE) return CommandCost(STR_METRO_UNDERGROUND_ERR_SURFACE_JOIN);
	}
	return CommandCost();
}

/**
 * Surface construction of rail on @p tile with @p bits: not above the metro, not joining it.
 * Not checked while the underground is swapped in (the metro builds its own depots with the vanilla command).
 */
CommandCost MetroCheckSurfaceRail(TileIndex tile, uint8_t bits)
{
	if (IsMetroOverlayActive() || _metro_overlay.empty()) return CommandCost();
	if (IsMetroOverlayTile(tile)) return CommandCost(STR_METRO_UNDERGROUND_ERR_ABOVE);
	for (DiagDirection dir : EnumRange(DiagDirection::End)) {
		if ((static_cast<TrackBits>(bits) & DiagdirReachesTracks(ReverseDiagDir(dir))) == TRACK_BIT_NONE) continue;
		TileIndex next = TileAddByDiagDir(tile, dir);
		if (!IsValidTile(next) || !IsMetroOverlayTile(next)) continue;
		DiagDirection tdir;
		if (GetMetroTransformerDir(next, tdir) && tdir == ReverseDiagDir(dir)) continue; // The transformer joins the surface here.
		if ((static_cast<TrackBits>(MetroOverlayTrackBits(next)) & DiagdirReachesTracks(dir)) != TRACK_BIT_NONE || MetroOverlayIsDepot(next)) {
			return CommandCost(STR_METRO_UNDERGROUND_ERR_SURFACE_JOIN);
		}
	}
	return CommandCost();
}

/* ---------------------------------------------------------------------------------------------- */
/* Commands                                                                                       */
/* ---------------------------------------------------------------------------------------------- */

static Money GetUndergroundPiecePrice(uint layer)
{
	return _price[Price::BuildRail] * _metro_layer_specs[layer - 1].cost_percent / 100;
}

/** Mix of the bits of a place; the same on every computer. */
static uint32_t RockHash(uint32_t x, uint32_t y, uint32_t salt)
{
	uint32_t h = _settings_game.game_creation.generation_seed ^ (x * 374761393U) ^ (y * 668265263U) ^ (salt * 2246822519U);
	h = (h ^ (h >> 15)) * 2654435761U;
	h = (h ^ (h >> 13)) * 3266489917U;
	return h ^ (h >> 16);
}

/**
 * Rock or mineral in the earth of a layer. It follows from the seed of the map only, so nothing is saved and old
 * games have deposits, too.
 * @param tile the tile
 * @param layer 1..3
 */
MetroRock GetMetroRock(TileIndex tile, uint layer)
{
	static_assert(std::size(_metro_rock_specs) == to_underlying(MetroRock::End));
	const int x = TileX(tile);
	const int y = TileY(tile);
	const int cx = x / METRO_ROCK_CELL;
	const int cy = y / METRO_ROCK_CELL;
	for (int j = cy - 1; j <= cy + 1; j++) {
		for (int i = cx - 1; i <= cx + 1; i++) {
			if (i < 0 || j < 0) continue;
			uint32_t h = RockHash(i, j, layer);
			if (h % 100 >= METRO_ROCK_CHANCE) continue;
			uint32_t g = RockHash(i, j, layer + 16);
			int dx = x - static_cast<int>(i * METRO_ROCK_CELL + GB(g, 0, 8) % METRO_ROCK_CELL);
			int dy = y - static_cast<int>(j * METRO_ROCK_CELL + GB(g, 8, 8) % METRO_ROCK_CELL);
			int r = METRO_ROCK_MIN_RADIUS + GB(g, 16, 8) % (METRO_ROCK_MAX_RADIUS - METRO_ROCK_MIN_RADIUS + 1);
			/* A ragged edge. */
			if (dx * dx + dy * dy > r * r + static_cast<int>(RockHash(x, y, layer + 32) % (2 * r + 1)) - r) continue;
			uint total = 0;
			for (const MetroRockSpec &spec : _metro_rock_specs) if (HasBit(spec.layers, layer - 1)) total += spec.weight;
			uint pick = RockHash(i, j, layer + 48) % total;
			for (uint k = 0; k < std::size(_metro_rock_specs); k++) {
				if (!HasBit(_metro_rock_specs[k].layers, layer - 1)) continue;
				if (pick < _metro_rock_specs[k].weight) return static_cast<MetroRock>(k);
				pick -= _metro_rock_specs[k].weight;
			}
		}
	}
	return MetroRock::None;
}

/** Price of digging a piece of track of the layer at a tile, with the rock there. */
static Money GetUndergroundPiecePriceAt(TileIndex tile, uint layer)
{
	MetroRock rock = GetMetroRock(tile, layer);
	Money price = GetUndergroundPiecePrice(layer);
	return rock == MetroRock::None ? price : price * _metro_rock_specs[to_underlying(rock)].cost_percent / 100;
}

/** Price of a piece of track of the layer. */
Money MetroGetUndergroundPiecePrice(uint layer)
{
	return GetUndergroundPiecePrice(layer);
}

/**
 * Pieces of a line of track between two tiles, the same ones that the selection of the autorail tool shows.
 * @param start start tile
 * @param end end tile
 * @param track the piece on the start tile
 * @return the pieces, or nothing if the tiles are not on such a line
 */
std::vector<std::pair<TileIndex, TrackBits>> MetroGetLinePieces(TileIndex start, TileIndex end, Track track)
{
	int dx = static_cast<int>(TileX(end)) - static_cast<int>(TileX(start));
	int dy = static_cast<int>(TileY(end)) - static_cast<int>(TileY(start));
	int step_x = dx < 0 ? -1 : 1;
	int step_y = dy < 0 ? -1 : 1;
	std::vector<std::pair<TileIndex, TrackBits>> pieces;
	auto add = [&](int x, int y, Track piece) {
		if (x * step_x < 0 || x * step_x > dx * step_x || y * step_y < 0 || y * step_y > dy * step_y) return;
		pieces.emplace_back(TileXY(TileX(start) + x, TileY(start) + y), TrackToTrackBits(piece));
	};
	if (track == TRACK_X || track == TRACK_Y) {
		if ((track == TRACK_X ? dy : dx) != 0) return {};
		int length = std::max(abs(dx), abs(dy));
		for (int i = 0; i <= length; i++) add(track == TRACK_X ? i * step_x : 0, track == TRACK_Y ? i * step_y : 0, track);
		return pieces;
	}
	/* Diagonals: x and y change in turns; the second piece of each pair lies one tile aside along y. */
	bool horizontal = track == TRACK_UPPER || track == TRACK_LOWER;
	if (abs(abs(dx) - abs(dy)) > 1) return {};
	if (dx != 0 && dy != 0 && (step_x == step_y) == horizontal) return {};
	int aside = track == TRACK_UPPER || track == TRACK_LEFT ? -1 : 1;
	for (int i = 0; i <= abs(dx); i++) {
		int x = i * step_x;
		int y = horizontal ? -x : x;
		add(x, y, track);
		add(x, y + aside, TrackToOppositeTrack(track));
	}
	/* The end tile must be on the line. */
	if (std::ranges::find(pieces, end, &std::pair<TileIndex, TrackBits>::first) == pieces.end()) return {};
	return pieces;
}

/** Forget the platforms whose station is gone: demolishing one tile of a station takes all of its tiles. */
extern void MetroDropLostPlatforms(); // Also used by afterload.cpp.
void MetroDropLostPlatforms()
{
	assert(!IsMetroOverlayActive());
	for (auto it = _metro_underground.begin(); it != _metro_underground.end();) {
		const TileIndex t{static_cast<uint32_t>(it->first >> 2)};
		if (it->second.depot == METRO_UNDERGROUND_PLATFORM) MetroOverlayDropIfClear(t);
		if (it->second.depot != METRO_UNDERGROUND_PLATFORM || IsMetroOverlayTile(t)) {
			++it;
			continue;
		}
		it = _metro_underground.erase(it);
		MarkTileDirtyByTile(t);
	}
}

/**
 * Build or remove underground track on a layer: one piece on one tile, or a line along X, Y or a diagonal.
 * @param flags type of operation
 * @param tile end tile
 * @param start start tile
 * @param layer 1..3 for -1..-3
 * @param track the piece on the start tile (a diagonal goes on with the opposite piece, as with surface track)
 * @param remove remove instead of build
 */
CommandCost CmdMetroBuildUndergroundTrack(DoCommandFlags flags, TileIndex tile, TileIndex start, uint8_t layer, Track track, bool remove)
{
	if (start >= Map::Size() || layer < 1 || layer > METRO_LAYER_COUNT || !IsValidTrack(track) || !Company::IsValidID(_current_company)) return CMD_ERROR;
	if (!remove && !IsMetroLayerAvailable(layer)) return CommandCostWithParam(STR_METRO_UNDERGROUND_ERR_LAYER_CLOSED, GetMetroLayerYear(layer));
	std::vector<std::pair<TileIndex, TrackBits>> pieces = MetroGetLinePieces(start, tile, track);
	if (pieces.empty()) return CommandCost(STR_METRO_UNDERGROUND_ERR_STRAIGHT);

	CommandCost cost(ExpensesType::Construction);
	CommandCost last_error(remove ? STR_METRO_UNDERGROUND_ERR_NO_TRACK : STR_ERROR_ALREADY_BUILT);
	bool done = false;
	for (auto [t, bit] : pieces) {
		uint64_t key = MetroUndergroundKey(t, layer);
		auto it = _metro_underground.find(key);
		if (remove) {
			if (it == _metro_underground.end() || (it->second.tracks & bit) == 0) continue;
			if (it->second.depot >= METRO_UNDERGROUND_TRANSFORMER && it->second.depot <= METRO_UNDERGROUND_TRANSFORMER + 3) {
				if (Owner{it->second.owner} != _current_company || MetroOverlayHasTrainOn(t)) {
					last_error = CommandCost(Owner{it->second.owner} != _current_company ? STR_ERROR_OWNED_BY : STR_ERROR_TRAIN_IN_THE_WAY);
					continue;
				}
				cost.AddCost(_price[Price::ClearRail] * METRO_TRANSFORMER_COST_FACTOR);
				done = true;
				if (flags.Test(DoCommandFlag::Execute)) {
					MetroOverlayRemoveTrack(t, it->second.tracks);
					_metro_underground.erase(it);
					if (IsTileType(t, TileType::Object) && GetObjectType(t) == OBJECT_METRO_ENTRANCE) {
						Command<Commands::LandscapeClear>::Do(flags, t);
					}
					MarkTileDirtyByTile(t);
				}
				continue;
			}
			if (it->second.depot == METRO_UNDERGROUND_PLATFORM) {
				/* A platform tile goes as a station tile, with the underground in the map. */
				if (Owner{it->second.owner} != _current_company) {
					last_error = CommandCost(STR_ERROR_OWNED_BY);
					continue;
				}
				CommandCost ret;
				{
					MetroUndergroundScope scope;
					ret = Command<Commands::LandscapeClear>::Do(flags, t);
				}
				if (ret.Failed()) {
					last_error = ret;
					continue;
				}
				cost.AddCost(ret.GetCost());
				done = true;
				if (flags.Test(DoCommandFlag::Execute)) MetroDropLostPlatforms();
				continue;
			}
			if (Owner{it->second.owner} != _current_company) {
				last_error = CommandCost(STR_ERROR_OWNED_BY);
				continue;
			}
			if (it->second.IsIncline()) {
				/* The whole incline goes. */
				const MetroUndergroundTile incline = it->second;
				DiagDirection down = incline.GetInclineDown();
				TileIndex top = t;
				for (uint i = 0; i < incline.GetInclineIndex(); i++) top = TileAddByDiagDir(top, ReverseDiagDir(down));
				TileIndex p = top;
				bool train = false;
				for (uint i = 0; i < incline.GetInclineLength(); i++, p = TileAddByDiagDir(p, down)) train |= MetroOverlayHasTrainOn(p);
				if (train) {
					last_error = CommandCost(STR_ERROR_TRAIN_IN_THE_WAY);
					continue;
				}
				p = top;
				for (uint i = 0; i < incline.GetInclineLength(); i++, p = TileAddByDiagDir(p, down)) {
					cost.AddCost(_price[Price::ClearRail] * _metro_layer_specs[layer - 1].cost_percent / 100);
					if (flags.Test(DoCommandFlag::Execute)) {
						MetroOverlayRemoveTrack(p, incline.tracks);
						_metro_underground.erase(MetroUndergroundKey(p, layer));
						MarkTileDirtyByTile(p);
					}
				}
				done = true;
				continue;
			}
			if (MetroOverlayHasTrainOn(t)) {
				last_error = CommandCost(STR_ERROR_TRAIN_IN_THE_WAY);
				continue;
			}
			cost.AddCost(_price[Price::ClearRail] * _metro_layer_specs[layer - 1].cost_percent / 100);
			done = true;
			if (flags.Test(DoCommandFlag::Execute)) {
				MetroOverlayRemoveTrack(t, bit);
				it->second.tracks &= ~bit;
				if (it->second.tracks == 0) _metro_underground.erase(it);
				MarkTileDirtyByTile(t);
			}
			continue;
		}

		if (it != _metro_underground.end()) {
			if (Owner{it->second.owner} != _current_company) {
				last_error = CommandCost(STR_ERROR_OWNED_BY);
				continue;
			}
			if ((it->second.tracks & bit) != 0) continue;
			if (it->second.IsIncline()) {
				last_error = CommandCost(STR_METRO_UNDERGROUND_ERR_INCLINE_HERE);
				continue;
			}
		}
		if (MetroOverlayHasSignals(t) && TracksOverlap(static_cast<TrackBits>(MetroOverlayTrackBits(t) | bit))) {
			last_error = CommandCost(STR_ERROR_MUST_REMOVE_SIGNALS_FIRST);
			continue;
		}
		CommandCost ret = MetroCheckUndergroundSurface(t, layer);
		if (ret.Succeeded()) ret = CheckOtherLayers(t, layer, bit);
		if (ret.Succeeded()) ret = CheckSurfaceJoin(t, bit);
		if (ret.Failed()) {
			last_error = ret;
			continue;
		}
		cost.AddCost(GetUndergroundPiecePriceAt(t, layer));
		done = true;
		if (flags.Test(DoCommandFlag::Execute)) {
			MetroUndergroundTile &ut = _metro_underground[key];
			ut.tracks |= bit;
			ut.owner = _current_company.base();
			MetroOverlayAddTrack(t, ut.owner, bit, GetMetroLayerRailType(layer));
			MarkTileDirtyByTile(t);
		}
	}
	return done ? cost : last_error;
}

/**
 * Build an incline from @p layer down to the next layer: a straight line of 2-3 tiles from @p start (upper end) to @p tile.
 * @param flags type of operation
 * @param tile lower end
 * @param start upper end
 * @param layer upper layer, 1..2
 */
CommandCost CmdMetroBuildIncline(DoCommandFlags flags, TileIndex tile, TileIndex start, uint8_t layer)
{
	if (start >= Map::Size() || layer < 1 || layer >= METRO_LAYER_COUNT || !Company::IsValidID(_current_company)) return CMD_ERROR;
	if (start == tile || (TileX(start) != TileX(tile) && TileY(start) != TileY(tile))) return CommandCost(STR_METRO_UNDERGROUND_ERR_INCLINE_LENGTH);
	uint length = DistanceManhattan(start, tile) + 1;
	if (length < METRO_INCLINE_MIN_LENGTH || length > METRO_INCLINE_MAX_LENGTH) return CommandCost(STR_METRO_UNDERGROUND_ERR_INCLINE_LENGTH);
	for (uint l : {static_cast<uint>(layer), static_cast<uint>(layer) + 1}) {
		if (!IsMetroLayerAvailable(l)) return CommandCostWithParam(STR_METRO_UNDERGROUND_ERR_LAYER_CLOSED, GetMetroLayerYear(l));
	}

	DiagDirection down = DiagdirBetweenTiles(start, tile);
	TrackBits bit = AxisToTrackBits(DiagDirToAxis(down));
	CommandCost cost(ExpensesType::Construction);
	TileIndex t = start;
	for (uint i = 0; i < length; i++, t = TileAddByDiagDir(t, down)) {
		if (_metro_underground.contains(MetroUndergroundKey(t, layer))) return CommandCost(STR_METRO_UNDERGROUND_ERR_INCLINE_FREE);
		/* The incline passes through both layers: the rules of both apply. */
		for (uint l : {static_cast<uint>(layer), static_cast<uint>(layer) + 1}) {
			CommandCost ret = MetroCheckUndergroundSurface(t, l);
			if (ret.Failed()) return ret;
		}
		CommandCost ret = CheckOtherLayers(t, layer, bit);
		if (ret.Succeeded()) ret = CheckSurfaceJoin(t, bit);
		if (ret.Failed()) return ret;
		cost.AddCost(GetUndergroundPiecePriceAt(t, layer + 1) * METRO_INCLINE_COST_PERCENT / 100);
	}
	if (flags.Test(DoCommandFlag::Execute)) {
		t = start;
		for (uint i = 0; i < length; i++, t = TileAddByDiagDir(t, down)) {
			MetroUndergroundTile &ut = _metro_underground[MetroUndergroundKey(t, layer)];
			ut.tracks = bit;
			ut.owner = _current_company.base();
			ut.incline = MetroUndergroundTile::MakeIncline(down, i, length);
			MetroOverlayAddTrack(t, ut.owner, bit, RAILTYPE_METRO_X); // Trains of both layers run on it.
			MarkTileDirtyByTile(t);
		}
	}
	return cost;
}

/**
 * Build a transformer (step 5): a one-tile piece of layer -1 at the exit of the metro where its trains go out onto
 * ordinary track of the surface and back; a portal stands on the surface. Expensive; trains slow down on it.
 * @param flags type of operation
 * @param tile the tile (free land on the surface)
 * @param dir direction to the surface track
 */
CommandCost CmdMetroBuildTransformer(DoCommandFlags flags, TileIndex tile, DiagDirection dir)
{
	if (!IsValidDiagDirection(dir) || !Company::IsValidID(_current_company)) return CMD_ERROR;
	if (!IsMetroLayerAvailable(1)) return CommandCostWithParam(STR_METRO_UNDERGROUND_ERR_LAYER_CLOSED, GetMetroLayerYear(1));
	if (IsMetroOverlayTile(tile)) return CommandCost(STR_METRO_UNDERGROUND_ERR_OTHER_LAYER);
	for (uint l = 1; l <= METRO_LAYER_COUNT; l++) {
		if (GetMetroUndergroundTile(tile, l) != nullptr) return CommandCost(STR_METRO_UNDERGROUND_ERR_OTHER_LAYER);
	}
	if (!IsTileType(tile, TileType::Clear) && !IsTileType(tile, TileType::Trees)) return CommandCost(STR_METRO_UNDERGROUND_ERR_ENTRANCE_PLACE);
	if (GetTileSlope(tile) != SLOPE_FLAT) return CommandCost(STR_ERROR_FLAT_LAND_REQUIRED);
	TileIndex surface = TileAddByDiagDir(tile, dir);
	if (!IsValidTile(surface) || IsMetroOverlayTile(surface)) return CommandCost(STR_METRO_UNDERGROUND_ERR_TRANSFORMER_SIDE);

	CommandCost cost(ExpensesType::Construction);
	CommandCost ret = Command<Commands::LandscapeClear>::Do(flags, tile);
	if (ret.Failed()) return ret;
	cost.AddCost(ret.GetCost());
	cost.AddCost(GetUndergroundPiecePrice(1) * METRO_TRANSFORMER_COST_FACTOR);
	if (flags.Test(DoCommandFlag::Execute)) {
		BuildObject(OBJECT_METRO_ENTRANCE, tile, _current_company, nullptr, static_cast<uint8_t>(1 + to_underlying(dir)));
		MetroUndergroundTile &ut = _metro_underground[MetroUndergroundKey(tile, 1)];
		ut.tracks = DiagDirToDiagTrackBits(dir);
		ut.owner = _current_company.base();
		ut.depot = static_cast<uint8_t>(METRO_UNDERGROUND_TRANSFORMER + to_underlying(dir));
		MetroOverlayAddTrack(tile, ut.owner, ut.tracks, RAILTYPE_METRO_1);
		MarkTileDirtyByTile(tile);
	}
	return cost;
}

/** Draw the portal of a transformer on the surface: the vanilla tunnel entrance on the track towards @p dir. */
void MetroDrawPortal(TileInfo *ti, DiagDirection dir)
{
	if (MetroHasSprite(MetroSpriteId::Portal)) {
		DrawGroundSprite(SPR_FLAT_GRASS_TILE, PAL_NONE);
		AddSortableSpriteToDraw(MetroSprite(MetroSpriteId::Portal, 0, to_underlying(dir)), PAL_NONE, ti->x, ti->y, ti->z, {{}, {TILE_SIZE, TILE_SIZE, 2 * TILE_HEIGHT}, {}}, IsTransparencySet(TransparencyOption::Structures));
		return;
	}
	const RailTypeInfo *rti = GetRailTypeInfo(RAILTYPE_RAIL);
	DrawGroundSprite(SPR_FLAT_BARE_LAND, PAL_NONE);
	DrawGroundSprite(DiagDirToAxis(dir) == Axis::X ? rti->base_sprites.single_x : rti->base_sprites.single_y, PAL_NONE);
	/* The tunnel mouth faces the surface track: the vanilla entrance of a tunnel going the other way. */
	SpriteID image = rti->base_sprites.tunnel + to_underlying(ReverseDiagDir(dir)) * 2;
	AddSortableSpriteToDraw(image, PAL_NONE, ti->x, ti->y, ti->z, {{}, {TILE_SIZE, TILE_SIZE, TILE_HEIGHT}, {}});
	AddSortableSpriteToDraw(image + 1, PAL_NONE, ti->x, ti->y, ti->z, {{}, {TILE_SIZE, TILE_SIZE, TILE_HEIGHT}, {}});
}

/**
 * Build or remove an underground depot on a layer (step 5): the vanilla train depot, built while the underground is
 * swapped into the map.
 * @param flags type of operation
 * @param tile the tile
 * @param layer 1..3
 * @param dir exit direction
 * @param remove remove the depot instead
 */
CommandCost CmdMetroBuildUndergroundDepot(DoCommandFlags flags, TileIndex tile, uint8_t layer, DiagDirection dir, bool remove)
{
	if (layer < 1 || layer > METRO_LAYER_COUNT || !IsValidDiagDirection(dir) || !Company::IsValidID(_current_company)) return CMD_ERROR;
	uint64_t key = MetroUndergroundKey(tile, layer);
	if (remove) {
		auto it = _metro_underground.find(key);
		if (it == _metro_underground.end() || it->second.depot == 0 || it->second.depot == METRO_UNDERGROUND_PLATFORM || !MetroOverlayIsDepot(tile)) return CommandCost(STR_METRO_UNDERGROUND_ERR_NO_DEPOT);
		if (Owner{it->second.owner} != _current_company) return CommandCost(STR_ERROR_OWNED_BY);
		CommandCost ret;
		{
			MetroUndergroundScope scope;
			ret = Command<Commands::LandscapeClear>::Do(flags, tile);
		}
		if (ret.Failed()) return ret;
		if (flags.Test(DoCommandFlag::Execute)) {
			MetroOverlayDropIfClear(tile);
			_metro_underground.erase(it);
			MarkTileDirtyByTile(tile);
		}
		return ret;
	}

	if (!IsMetroLayerAvailable(layer)) return CommandCostWithParam(STR_METRO_UNDERGROUND_ERR_LAYER_CLOSED, GetMetroLayerYear(layer));
	if (IsMetroOverlayTile(tile)) return CommandCost(STR_METRO_UNDERGROUND_ERR_OTHER_LAYER);
	CommandCost ret = MetroCheckUndergroundSurface(tile, layer);
	if (ret.Succeeded()) ret = CheckSurfaceJoin(tile, DiagDirToDiagTrackBits(dir));
	if (ret.Failed()) return ret;

	MetroOverlayPrepareBlank(tile);
	{
		MetroUndergroundScope scope;
		ret = Command<Commands::BuildRailDepot>::Do(flags, tile, GetMetroLayerRailType(layer), dir);
	}
	MetroOverlayDropIfClear(tile);
	if (ret.Failed()) return ret;
	ret.AddCost(GetUndergroundPiecePriceAt(tile, layer) * 4); // Digging the hall.
	if (flags.Test(DoCommandFlag::Execute)) {
		MetroUndergroundTile &ut = _metro_underground[key];
		ut.depot = static_cast<uint8_t>(to_underlying(dir) + 1);
		ut.owner = _current_company.base();
		MarkTileDirtyByTile(tile);
	}
	return ret;
}

/**
 * Blow up everything of the company on a layer of an area: track, inclines, platforms, depots, transformers, and the
 * entrance pavilions above (dynamite in the underground view).
 * @param flags type of operation
 * @param tile end tile of the area
 * @param start start tile of the area
 * @param layer 1..3
 * @param diagonal the area is a diagonal one
 */
CommandCost CmdMetroClearUnderground(DoCommandFlags flags, TileIndex tile, TileIndex start, uint8_t layer, bool diagonal)
{
	if (start >= Map::Size() || layer < 1 || layer > METRO_LAYER_COUNT || !Company::IsValidID(_current_company)) return CMD_ERROR;

	CommandCost cost(ExpensesType::Construction);
	CommandCost last_error(STR_METRO_UNDERGROUND_ERR_NOTHING_HERE);
	bool done = false;
	std::set<uint64_t> inclines; // Upper ends of the inclines already counted: they go as a whole.
	Money money = GetAvailableMoneyForCommand();

	for (OrthogonalOrDiagonalTileIterator iter(tile, start, diagonal); *iter != INVALID_TILE; ++iter) {
		const TileIndex t = *iter;
		bool here = false;
		auto add = [&](auto &&remove) {
			CommandCost ret = remove(DoCommandFlags{flags}.Reset(DoCommandFlag::Execute));
			if (ret.Failed()) {
				last_error = std::move(ret);
				return;
			}
			if (flags.Test(DoCommandFlag::Execute)) {
				money -= ret.GetCost();
				if (ret.GetCost() > 0 && money < 0) {
					cost.SetAdditionalCashRequired(ret.GetCost());
					return;
				}
				remove(flags);
			}
			cost.AddCost(ret.GetCost());
			here = true;
		};
		/* An incline belongs to the layer above it but reaches this one too. */
		for (uint8_t l = layer; l >= 1 && l + 1 >= layer; l--) {
			const MetroUndergroundTile *found = GetMetroUndergroundTile(t, l);
			if (found == nullptr || (l != layer && !found->IsIncline())) continue;
			const MetroUndergroundTile ut = *found;
			if (ut.IsIncline()) {
				TileIndex top = t;
				for (uint i = 0; i < ut.GetInclineIndex(); i++) top = TileAddByDiagDir(top, ReverseDiagDir(ut.GetInclineDown()));
				if (!inclines.insert(MetroUndergroundKey(top, l)).second) continue;
			}
			if (ut.tracks == 0) {
				add([&](DoCommandFlags f) { return Command<Commands::MetroBuildUndergroundDepot>::Do(f, t, l, DiagDirection::NE, true); });
				continue;
			}
			for (Track track : SetTrackBitIterator(static_cast<TrackBits>(ut.tracks))) {
				add([&](DoCommandFlags f) { return Command<Commands::MetroBuildUndergroundTrack>::Do(f, t, t, l, track, true); });
			}
			if (cost.GetAdditionalCashRequired() > 0) return cost;
		}
		/* A pavilion on the surface is seen here as well; the portal of a transformer went with its track. */
		if (IsTileType(t, TileType::Object) && GetObjectType(t) == OBJECT_METRO_ENTRANCE && Object::GetByTile(t)->view == 0) {
			add([&](DoCommandFlags f) { return Command<Commands::LandscapeClear>::Do(DoCommandFlags{f}.Reset(DoCommandFlag::Auto), t); });
		}
		if (cost.GetAdditionalCashRequired() > 0) return cost;
		if (!here) continue;
		done = true;
		if (flags.Test(DoCommandFlag::Execute) && _pause_mode.None()) {
			CreateEffectVehicle(TileX(t) * TILE_SIZE + TILE_SIZE / 2, TileY(t) * TILE_SIZE + TILE_SIZE / 2, METRO_UNDERGROUND_EFFECT_Z, tile == start ? EV_EXPLOSION_SMALL : EV_EXPLOSION_LARGE);
		}
	}
	return done ? cost : last_error;
}

/** Whether an entrance of the company (pavilion, sidewalk or basement) stands within #METRO_ENTRANCE_PLATFORM_RADIUS of the tile. */
static bool HasEntranceNear(TileIndex tile, Owner owner)
{
	bool found = false;
	MetroForEachEntranceNear(TileArea(tile, 1, 1), METRO_ENTRANCE_PLATFORM_RADIUS, owner, [&](TileIndex) { found = true; });
	return found;
}

/**
 * Build platforms of an underground station: the vanilla railway station, built while the underground is swapped into
 * the map. Straight track of the company in the way becomes a platform, as on the surface.
 * @param flags type of operation
 * @param tile northern corner
 * @param layer 1..3
 * @param axis direction of the tracks
 * @param numtracks number of tracks
 * @param plat_len length of the platforms
 * @param to_join station to join, NEW_STATION, or StationID::Invalid() to choose by the entrance and the neighbours
 */
CommandCost CmdMetroBuildUndergroundStation(DoCommandFlags flags, TileIndex tile, uint8_t layer, Axis axis, uint8_t numtracks, uint8_t plat_len, StationID to_join)
{
	if (layer < 1 || layer > METRO_LAYER_COUNT || !IsValidAxis(axis) || numtracks == 0 || plat_len == 0 || !Company::IsValidID(_current_company)) return CMD_ERROR;
	if (!IsMetroLayerAvailable(layer)) return CommandCostWithParam(STR_METRO_UNDERGROUND_ERR_LAYER_CLOSED, GetMetroLayerYear(layer));
	if (std::max(numtracks, plat_len) > _settings_game.station.station_spread) return CommandCost(STR_ERROR_STATION_TOO_SPREAD_OUT);
	const uint w = axis == Axis::X ? plat_len : numtracks;
	const uint h = axis == Axis::X ? numtracks : plat_len;
	if (TileX(tile) + w >= Map::SizeX() || TileY(tile) + h >= Map::SizeY()) return CommandCost(STR_ERROR_TOO_CLOSE_TO_EDGE_OF_MAP);
	const TrackBits bit = AxisToTrackBits(axis);
	const TileArea area(tile, w, h);

	bool entrance = false;
	for (TileIndex t : area) {
		const MetroUndergroundTile *ut = GetMetroUndergroundTile(t, layer);
		const bool own_track = ut != nullptr && ut->depot == 0 && !ut->IsIncline() && ut->tracks == bit && MetroOverlayTrackBits(t) == bit && Owner{ut->owner} == _current_company;
		if (!own_track && (ut != nullptr || IsMetroOverlayTile(t))) return CommandCost(STR_METRO_UNDERGROUND_ERR_PLATFORM_FREE);
		CommandCost ret = MetroCheckUndergroundSurface(t, layer);
		if (ret.Succeeded()) ret = CheckOtherLayers(t, layer, bit);
		if (ret.Succeeded()) ret = CheckSurfaceJoin(t, bit);
		if (ret.Failed()) return ret;
		entrance |= HasEntranceNear(t, _current_company);
	}
	if (!entrance) return CommandCost(STR_METRO_UNDERGROUND_ERR_NO_ENTRANCE);

	/* An entrance near the platform that touches a station of the company joins the platform to it (DESIGN.md "Вход"). */
	const StationID join = to_join == StationID::Invalid() ? MetroFindEntranceJoinStation(area, _current_company) : to_join;
	for (TileIndex t : area) MetroOverlayPrepareBlank(t);
	CommandCost ret;
	{
		MetroUndergroundScope scope;
		ret = Command<Commands::BuildRailStation>::Do(flags, area.tile, GetMetroLayerRailType(layer), axis, numtracks, plat_len, STAT_CLASS_DFLT, 0, join, false);
		if (to_join != join && ret.Failed()) ret = Command<Commands::BuildRailStation>::Do(flags, area.tile, GetMetroLayerRailType(layer), axis, numtracks, plat_len, STAT_CLASS_DFLT, 0, StationID::Invalid(), false);
	}
	for (TileIndex t : area) MetroOverlayDropIfClear(t);
	if (ret.Failed()) return ret;
	for (TileIndex t : area) ret.AddCost(GetUndergroundPiecePriceAt(t, layer) * 3); // Digging the hall.
	if (flags.Test(DoCommandFlag::Execute)) {
		for (TileIndex t : area) {
			MetroUndergroundTile &ut = _metro_underground[MetroUndergroundKey(t, layer)];
			ut.tracks = bit;
			ut.owner = _current_company.base();
			ut.depot = METRO_UNDERGROUND_PLATFORM;
			MarkTileDirtyByTile(t);
		}
	}
	return ret;
}

/**
 * Remove the platforms of the company on a layer of an area.
 * @param flags type of operation
 * @param tile end tile of the area
 * @param start start tile of the area
 * @param layer 1..3
 * @param keep_rail leave the track of the platforms
 */
CommandCost CmdMetroRemoveUndergroundStation(DoCommandFlags flags, TileIndex tile, TileIndex start, uint8_t layer, bool keep_rail)
{
	if (start >= Map::Size() || layer < 1 || layer > METRO_LAYER_COUNT || !Company::IsValidID(_current_company)) return CMD_ERROR;
	CommandCost cost(ExpensesType::Construction);
	CommandCost last_error(STR_ERROR_THERE_IS_NO_STATION);
	bool done = false;
	for (TileIndex t : TileArea(start, tile)) {
		auto it = _metro_underground.find(MetroUndergroundKey(t, layer));
		if (it == _metro_underground.end() || it->second.depot != METRO_UNDERGROUND_PLATFORM) continue;
		CommandCost ret;
		{
			MetroUndergroundScope scope;
			ret = Command<Commands::RemoveFromRailStation>::Do(flags, t, t, keep_rail);
		}
		if (ret.Failed()) {
			last_error = std::move(ret);
			continue;
		}
		cost.AddCost(ret.GetCost());
		done = true;
		if (flags.Test(DoCommandFlag::Execute)) {
			if (MetroOverlayTrackBits(t) != 0) {
				it->second.depot = 0;
			} else {
				MetroOverlayDropIfClear(t);
				_metro_underground.erase(it);
			}
			MarkTileDirtyByTile(t);
		}
	}
	return done ? cost : last_error;
}

/** A click on a tile in the underground view: opens the window of an underground depot. */
bool MetroClickUndergroundTile(TileIndex tile)
{
	if (!_metro_underground_view) return false;
	if (StationID st = MetroOverlayStationIndex(tile); st != StationID::Invalid()) {
		ShowStationViewWindow(st);
		return true;
	}
	if (!MetroOverlayIsDepot(tile)) return false;
	ShowDepotWindow(tile, VehicleType::Train);
	return true;
}

/** How much farther than the platforms the catchment of an underground station may reach (its entrances). */
uint MetroEntranceCatchmentMargin()
{
	return METRO_ENTRANCE_PLATFORM_RADIUS;
}

/** Add the catchment of the entrances of the company near the platforms of an underground station (DESIGN.md: each entrance widens it). */
void MetroAddEntranceCatchment(Station *st)
{
	uint r = st->GetCatchmentRadius();
	/* Within the initialized catchment area only. */
	TileArea bounds = TileArea{st->spread}.Expand(r + METRO_ENTRANCE_PLATFORM_RADIUS);
	MetroForEachEntranceNear(st->train_station, METRO_ENTRANCE_PLATFORM_RADIUS, st->owner, [&](TileIndex t) {
		for (TileIndex c : TileArea(t, 1, 1).Expand(r)) {
			if (bounds.Contains(c)) st->catchment_tiles.SetTile(c);
		}
	});
}

/** Rail type an underground tile gets from its layer records (saves before the metro rail types). */
static RailType RailTypeOfUndergroundTile(TileIndex tile)
{
	RailType rt = INVALID_RAILTYPE;
	for (uint l = 1; l <= METRO_LAYER_COUNT; l++) {
		const MetroUndergroundTile *ut = GetMetroUndergroundTile(tile, l);
		if (ut == nullptr) continue;
		RailType lrt = ut->IsIncline() ? RAILTYPE_METRO_X : GetMetroLayerRailType(l);
		rt = (rt == INVALID_RAILTYPE || rt == lrt) ? lrt : RAILTYPE_METRO_X;
	}
	return rt == INVALID_RAILTYPE ? RAILTYPE_METRO_1 : rt;
}

void MetroUndergroundAfterLoadRailTypes()
{
	MetroOverlayConvertRailTypes(RailTypeOfUndergroundTile);
}

/** Whether the station has platforms under the ground (its catchment is computed with the underground in the map). */
bool MetroStationIsUnderground(const BaseStation *st)
{
	if (_metro_overlay.empty()) return false;
	const Station *s = Station::IsExpected(st) ? Station::From(st) : nullptr;
	return s != nullptr && !s->train_station.IsEmpty() && IsMetroOverlayTile(s->train_station.tile);
}

/**
 * Build an entrance pavilion of the metro on a free tile.
 * @param flags type of operation
 * @param tile the tile
 * @param layer layer it leads to (used by the stations later)
 */
CommandCost CmdMetroBuildEntrance(DoCommandFlags flags, TileIndex tile, [[maybe_unused]] uint8_t layer)
{
	if (!Company::IsValidID(_current_company)) return CMD_ERROR;
	if (!IsMetroLayerAvailable(1)) return CommandCostWithParam(STR_METRO_UNDERGROUND_ERR_LAYER_CLOSED, GetMetroLayerYear(1));
	if (IsTileType(tile, TileType::Water)) return CommandCost(STR_ERROR_CAN_T_BUILD_ON_WATER);
	if (IsSteepSlope(GetTileSlope(tile))) return CommandCost(STR_ERROR_LAND_SLOPED_IN_WRONG_DIRECTION);
	if (!IsTileType(tile, TileType::Clear) && !IsTileType(tile, TileType::Trees)) return CommandCost(STR_METRO_UNDERGROUND_ERR_ENTRANCE_PLACE);

	CommandCost cost(ExpensesType::Construction);
	CommandCost ret = Command<Commands::LandscapeClear>::Do(flags, tile);
	if (ret.Failed()) return ret;
	cost.AddCost(ret.GetCost());
	cost.AddCost(_price[Price::BuildRail] * METRO_ENTRANCE_COST_FACTOR);
	if (GetTileSlope(tile) != SLOPE_FLAT) cost.AddCost(_price[Price::BuildFoundation]);
	if (flags.Test(DoCommandFlag::Execute)) {
		BuildObject(OBJECT_METRO_ENTRANCE, tile, _current_company, nullptr, 0);
		MarkTileDirtyByTile(tile);
		MetroStationsRecomputeNear(tile);
	}
	return cost;
}

/* ---------------------------------------------------------------------------------------------- */
/* The view "surface / underground" (step 2)                                                      */
/* ---------------------------------------------------------------------------------------------- */

/** Transparency options turned on for the underground view: everything above ground. */
static const TransparencyOptions METRO_VIEW_TRANSPARENT{TransparencyOption::Trees, TransparencyOption::Houses, TransparencyOption::Industries,
		TransparencyOption::Buildings, TransparencyOption::Bridges, TransparencyOption::Structures, TransparencyOption::Catenary};

static void SetUndergroundView(bool underground)
{
	if (_metro_underground_view == underground) return;
	_metro_underground_view = underground;
	if (_metro_underground_view) {
		_metro_view_transparency = METRO_VIEW_TRANSPARENT;
		if (_metro_underground_view_layer < 1 || _metro_underground_view_layer > METRO_LAYER_COUNT) _metro_underground_view_layer = 1;
	} else {
		_metro_view_transparency = {};
	}
	MarkWholeScreenDirty();
	SetWindowClassesDirty(WindowClass::MetroUndergroundToolbar);
	SetWindowClassesDirty(WindowClass::BuildToolbar);
	SetWindowClassesDirty(WindowClass::TransparencyToolbar);
}

void MetroToggleUndergroundView()
{
	/* The underground is flat: every viewport keeps the tile in its middle, not the height. */
	std::vector<std::pair<Window *, Point>> places;
	for (Window *w : Window::Iterate()) {
		if (w->viewport == nullptr) continue;
		ClearViewportLandPixelCache(w->viewport);
		if (w->viewport->follow_vehicle != VehicleID::Invalid()) continue;
		places.emplace_back(w, InverseRemapCoords2(w->viewport->scrollpos_x + w->viewport->virtual_width / 2, w->viewport->scrollpos_y + w->viewport->virtual_height / 2, true));
	}
	SetUndergroundView(!_metro_underground_view);
	for (auto [w, pt] : places) ScrollWindowTo(pt.x, pt.y, -1, w, true);
}

/**
 * Height at which something of the map is shown: the underground view is flat, and in the surface view the things under
 * the ground (at height 0) are placed on the land above them.
 */
int MetroViewZ(int x, int y, int z)
{
	if (_metro_underground_view) return 0;
	if (z != 0 || _metro_overlay.empty() || x < 0 || y < 0 || x >= static_cast<int>(Map::SizeX() * TILE_SIZE) || y >= static_cast<int>(Map::SizeY() * TILE_SIZE)) return z;
	TileIndex tile = TileVirtXY(x, y);
	return IsMetroOverlayTile(tile) ? static_cast<int>(TilePixelHeight(tile)) : z;
}

MetroSurfaceSprites _metro_surface_sprites = MetroSurfaceSprites::Normal;

/** What stays of the surface in the underground view: the shadows of what the shallow layers must go around, and the entrances. */
MetroSurfaceSprites MetroSurfaceSpritesOfTile(TileIndex tile)
{
	if (tile == INVALID_TILE) return MetroSurfaceSprites::Normal; // Outside the map.
	switch (GetTileType(tile)) {
		case TileType::Object:
			if (IsMetroEntranceObject(GetObjectType(tile))) return MetroSurfaceSprites::Building;
			[[fallthrough]];
		case TileType::House:
		case TileType::Industry: return MetroSurfaceSprites::Ghost;
		default: return MetroSurfaceSprites::Dropped;
	}
}

/** Whether a vehicle is drawn (and can be clicked) in the current view: trains of the metro only under the ground, all others only above. */
bool MetroIsVehicleShown(const Vehicle *v)
{
	if (v->type == VehicleType::Effect && v->z_pos < 0) return _metro_underground_view;
	return MetroIsVehicleUnderground(v) == _metro_underground_view;
}

/** Whether a vehicle runs on another layer than the one shown. */
bool MetroIsVehicleFaded(const Vehicle *v)
{
	if (!_metro_underground_view || !MetroIsVehicleUnderground(v)) return false;
	if (GetMetroUndergroundTile(v->tile, _metro_underground_view_layer) != nullptr) return false;
	if (_metro_underground_view_layer < 2) return true;
	const MetroUndergroundTile *above = GetMetroUndergroundTile(v->tile, _metro_underground_view_layer - 1);
	return above == nullptr || !above->IsIncline();
}

/** Tooltip of the rock under the cursor in the underground view. */
bool MetroShowUndergroundTooltip(Window *w, TileIndex tile)
{
	if (!_metro_underground_view) return false;
	MetroRock rock = GetMetroRock(tile, _metro_underground_view_layer);
	if (rock == MetroRock::None) return true; // No names of the streets above either.
	const MetroRockSpec &spec = _metro_rock_specs[to_underlying(rock)];
	GuiShowTooltips(w, GetEncodedRawString(GetString(STR_METRO_ROCK_TOOLTIP, spec.name, spec.cost_percent, GetUndergroundPiecePriceAt(tile, _metro_underground_view_layer))), TooltipCloseCondition::Hover);
	return true;
}

void MetroCycleUndergroundLayer()
{
	_metro_underground_view_layer = _metro_underground_view_layer >= METRO_LAYER_COUNT ? 1 : _metro_underground_view_layer + 1;
	if (!_metro_underground_view) MetroToggleUndergroundView();
	MarkWholeScreenDirty();
	SetWindowClassesDirty(WindowClass::MetroUndergroundToolbar);
	SetWindowClassesDirty(WindowClass::BuildToolbar);
}

/** Draw the track of one underground tile; @p bright for the chosen layer, else faded. */
static void DrawUndergroundTrack(const TileInfo *ti, const MetroUndergroundTile &ut, bool bright)
{
	const RailTypeInfo *rti = GetRailTypeInfo(RAILTYPE_RAIL);
	PaletteID pal = bright ? PAL_NONE : PALETTE_TO_TRANSPARENT;
	SpriteID transparent = bright ? 0 : (1 << PALETTE_MODIFIER_TRANSPARENT);
	if (bright) {
		/* Dark tunnel ground under the chosen layer. */
		DrawGroundSpriteAt(SPR_FLAT_BARE_LAND + SlopeToSpriteOffset(ti->tileh), PALETTE_TO_TRANSPARENT, 0, 0, 0);
	}
	if (ut.IsIncline()) {
		/* The sloped piece rises towards the upper end. */
		DrawGroundSpriteAt((rti->base_sprites.single_sloped + to_underlying(ReverseDiagDir(ut.GetInclineDown()))) | transparent, pal, 0, 0, 0);
		return;
	}
	const SpriteID pieces[] = {
		rti->base_sprites.single_x, rti->base_sprites.single_y, rti->base_sprites.single_n,
		rti->base_sprites.single_s, rti->base_sprites.single_w, rti->base_sprites.single_e,
	};
	for (Track t : SetTrackBitIterator(static_cast<TrackBits>(ut.tracks))) DrawGroundSpriteAt(pieces[t] | transparent, pal, 0, 0, 0);
}

/** Whether track of the layer can pass the tile neither along X nor along Y (own things of the layer are no obstacle). */
static bool IsUndergroundTileBlocked(TileIndex tile, uint layer)
{
	if (const MetroUndergroundTile *ut = GetMetroUndergroundTile(tile, layer); ut != nullptr) return Owner{ut->owner} != _local_company;
	if (layer > 1) {
		const MetroUndergroundTile *above = GetMetroUndergroundTile(tile, layer - 1);
		if (above != nullptr && above->IsIncline()) return Owner{above->owner} != _local_company;
	}
	if (MetroCheckUndergroundSurface(tile, layer).Failed()) return true;
	for (TrackBits bit : {TRACK_BIT_X, TRACK_BIT_Y}) {
		if (CheckOtherLayers(tile, layer, bit).Succeeded() && CheckSurfaceJoin(tile, bit).Succeeded()) return false;
	}
	return true;
}

/** Outline of a station of the surface: a red line along the edges where the station ends. */
static void DrawSurfaceStationOutline(TileIndex tile)
{
	if (!IsTileType(tile, TileType::Station) || IsBuoy(tile) || !MetroHasSprite(MetroSpriteId::StationOutline)) return;
	for (DiagDirection dir : EnumRange(DiagDirection::End)) {
		TileIndex next = TileAddByDiagDir(tile, dir);
		if (IsValidTile(next) && IsTileType(next, TileType::Station) && GetStationIndex(next) == GetStationIndex(tile) && !IsBuoy(next)) continue;
		DrawGroundSpriteAt(MetroSprite(MetroSpriteId::StationOutline, 0, to_underlying(dir)), PAL_NONE, 0, 0, 0);
	}
}

/** The same outline for platforms of the metro on another layer than the one shown. */
static void DrawOtherLayerStationOutline(TileIndex tile)
{
	const StationID station = MetroOverlayStationIndex(tile);
	if (station == StationID::Invalid() || GetMetroUndergroundTile(tile, _metro_underground_view_layer) != nullptr || !MetroHasSprite(MetroSpriteId::StationOutline)) return;
	for (DiagDirection dir : EnumRange(DiagDirection::End)) {
		TileIndex next = TileAddByDiagDir(tile, dir);
		if (IsValidTile(next) && MetroOverlayStationIndex(next) == station) continue;
		DrawGroundSpriteAt(MetroSprite(MetroSpriteId::StationOutline, 0, to_underlying(dir)), PAL_NONE, 0, 0, 0);
	}
}

static void DrawUndergroundLayers(const TileInfo *ti);

void MetroUndergroundDrawTile(const TileInfo *ti)
{
	if (!_metro_underground_view) return;
	/* Earth everywhere, as freshly cleared land (the buildings above are translucent); deeper layers darker. */
	uint offset = SlopeToSpriteOffset(ti->tileh);
	MetroSpriteId own = static_cast<MetroSpriteId>(to_underlying(MetroSpriteId::GroundLayer1) + _metro_underground_view_layer - 1);
	if (MetroHasSprite(own)) {
		/* Own earth of the layer from PNG files, one per slope. */
		DrawGroundSpriteAt(MetroSprite(own, SPR_FLAT_BARE_LAND + offset, offset), PAL_NONE, 0, 0, 0);
	} else {
		DrawGroundSpriteAt(SPR_FLAT_BARE_LAND + offset, PAL_NONE, 0, 0, 0);
		for (uint i = 1; i < _metro_underground_view_layer; i++) {
			DrawGroundSpriteAt((SPR_FLAT_BARE_LAND + offset) | (1 << PALETTE_MODIFIER_TRANSPARENT), PALETTE_TO_TRANSPARENT, 0, 0, 0);
		}
	}
	MetroRock rock = GetMetroRock(ti->tile, _metro_underground_view_layer);
	if (rock != MetroRock::None && MetroHasSprite(MetroSpriteId::RockFirst)) {
		MetroSpriteId sprite = static_cast<MetroSpriteId>(to_underlying(MetroSpriteId::RockFirst) + to_underlying(rock));
		DrawGroundSpriteAt(MetroSprite(sprite, SPR_FLAT_ROCKY_LAND_1 + offset, offset), PAL_NONE, 0, 0, 0);
	}
	const bool blocked = _metro_show_blocked && MetroHasSprite(MetroSpriteId::Blocked) && IsUndergroundTileBlocked(ti->tile, _metro_underground_view_layer);
	if (blocked) DrawGroundSpriteAt(MetroSprite(MetroSpriteId::Blocked, 0), PAL_NONE, 0, 0, 0);
	/* Decorations in the earth where no metro is: placeholders (rocks) for fossils, dinosaur skeletons, worms... */
	if (!blocked && rock == MetroRock::None && GetMetroUndergroundTile(ti->tile, _metro_underground_view_layer) == nullptr) {
		uint32_t hash = (ti->tile.base() * 2654435761U) ^ (_metro_underground_view_layer * 40503U);
		if ((hash >> 8) % METRO_UNDERGROUND_DECOR_RARITY != 0) {
			/* Nothing here. */
		} else if (MetroHasSprite(MetroSpriteId::Decoration)) {
			/* Layer -1: roots, pipes, ruins, a chest; -2: skeletons, ammonites, a mine cart, mushrooms; -3: crystals, a lake, mushrooms, ruins. */
			static const uint8_t decor[3][8] = { { 4, 4, 4, 2, 2, 2, 9, 7 }, { 0, 0, 1, 1, 1, 6, 6, 8 }, { 3, 3, 3, 5, 5, 6, 6, 9 } };
			if (offset == 0) DrawGroundSpriteAt(MetroSprite(MetroSpriteId::Decoration, 0, decor[(_metro_underground_view_layer - 1) % 3][(hash >> 20) % 8]), PAL_NONE, 0, 0, 0);
		} else DrawGroundSpriteAt(((hash >> 20) & 1 ? SPR_FLAT_ROCKY_LAND_1 : SPR_FLAT_ROCKY_LAND_2) + offset, PAL_NONE, 0, 0, 0);
	}
	DrawUndergroundLayers(ti);
	DrawSurfaceStationOutline(ti->tile);
	DrawOtherLayerStationOutline(ti->tile);
}

/** Draw what is built under the ground on the tile: other layers faded first, the chosen one bright on top. */
static void DrawUndergroundLayers(const TileInfo *ti)
{
	if (_metro_underground.empty()) return;
	const uint offset = SlopeToSpriteOffset(ti->tileh);
	for (uint layer = 1; layer <= METRO_LAYER_COUNT; layer++) {
		const MetroUndergroundTile *ut = GetMetroUndergroundTile(ti->tile, layer);
		if (ut == nullptr) continue;
		bool chosen = layer == _metro_underground_view_layer || (ut->IsIncline() && layer + 1 == _metro_underground_view_layer);
		if (!chosen) DrawUndergroundTrack(ti, *ut, false);
	}
	for (uint layer = 1; layer <= METRO_LAYER_COUNT; layer++) {
		const MetroUndergroundTile *ut = GetMetroUndergroundTile(ti->tile, layer);
		if (ut == nullptr) continue;
		bool chosen = layer == _metro_underground_view_layer || (ut->IsIncline() && layer + 1 == _metro_underground_view_layer);
		if (!chosen) continue;
		if (IsMetroOverlayTile(ti->tile) && !ut->IsIncline()) {
			/* Dark tunnel ground, then the real tile of the underground. */
			DrawGroundSpriteAt(SPR_FLAT_BARE_LAND + SlopeToSpriteOffset(ti->tileh), PALETTE_TO_TRANSPARENT, 0, 0, 0);
			TileInfo uti = *ti;
			MetroOverlayDrawTile(&uti);
			/* Walls of the tunnel, a lamp here and there. */
			if (ut->depot == 0 && offset == 0 && (ut->tracks == TRACK_BIT_X || ut->tracks == TRACK_BIT_Y) && MetroHasSprite(MetroSpriteId::Tunnel)) {
				bool y = ut->tracks == TRACK_BIT_Y;
				bool lamp = (y ? TileY(ti->tile) : TileX(ti->tile)) % METRO_TUNNEL_LAMP_STEP == 0;
				DrawGroundSpriteAt(MetroSprite(MetroSpriteId::Tunnel, 0, (y ? 1 : 0) + (lamp ? 2 : 0)), PAL_NONE, 0, 0, 0);
			}
			break;
		}
		DrawUndergroundTrack(ti, *ut, true);
	}
}

/* ---------------------------------------------------------------------------------------------- */
/* Construction window                                                                            */
/* ---------------------------------------------------------------------------------------------- */

/** Rows of the underground tools. */
enum MetroUndergroundRow : int {
	MUR_LINE,   ///< Track, dragged in any direction with the autorail tool.
	MUR_DEPOT,  ///< Underground depot.
	MUR_ENTRANCE, ///< Entrance pavilion.
	MUR_STATION, ///< Underground platforms.
	MUR_SIGNALS, ///< Signals.
	MUR_INCLINE, ///< Incline to the next deeper layer, dragged from the upper end.
	MUR_TRANSFORMER, ///< Transformer to the surface.
	MUR_REMOVE, ///< Switch the tools to removal.
	MUR_UPGRADE, ///< Upgrade an underground station (click a platform).
	MUR_VIEW,   ///< View "surface / underground" (Ctrl+U).
	MUR_BLOCKED, ///< Paint the tiles where the layer cannot pass.
	MUR_EXTRA_ENTRANCE, ///< Entrance on a sidewalk (road tile) or in a basement (house); Ctrl removes.
	MUR_MALLS,   ///< Window of the underground malls.
	MUR_COUNT,
};

static const Track _metro_corner_tracks[] = { TRACK_UPPER, TRACK_RIGHT, TRACK_LOWER, TRACK_LEFT };

/** Construction of the metro (levels -1..-3 of the rail toolbar); the layer is the one shown in the underground view. */
struct MetroUndergroundTools : MetroLevelTools {
	uint8_t Layer() const { return _metro_underground_view_layer; }

	int RowCount() const override { return MUR_COUNT; }
	bool IsRowActive(int row) const override { return row == MUR_VIEW ? _metro_underground_view : (row == MUR_BLOCKED ? _metro_show_blocked : row == this->selected); }
	/** Most tools are the ordinary buttons of the rail toolbar. */
	WidgetID RowWidget(int row) const override
	{
		switch (row) {
			case MUR_LINE:        return WID_RAT_AUTORAIL;
			case MUR_DEPOT:       return WID_RAT_BUILD_DEPOT;
			case MUR_ENTRANCE:    return WID_RAT_BUILD_WAYPOINT;
			case MUR_STATION:     return WID_RAT_BUILD_STATION;
			case MUR_SIGNALS:     return WID_RAT_BUILD_SIGNALS;
			case MUR_INCLINE:     return WID_RAT_BUILD_BRIDGE;
			case MUR_TRANSFORMER: return WID_RAT_BUILD_TUNNEL;
			case MUR_REMOVE:      return WID_RAT_REMOVE;
			case MUR_UPGRADE:     return WID_RAT_CONVERT_RAIL;
			default:              return INVALID_WIDGET;
		}
	}
	StringID Hint() const override { return STR_METRO_UNDERGROUND_TOOLBAR_HINT; }

	SpriteID GetRowSprite(int row) const override
	{
		static const SpriteID sprites[MUR_COUNT] = {
			SPR_IMG_AUTORAIL, SPR_IMG_DEPOT_RAIL, SPR_IMG_TOWN, SPR_IMG_RAIL_STATION, SPR_IMG_RAIL_SIGNALS, SPR_IMG_TERRAFORM_DOWN,
			SPR_IMG_TUNNEL_RAIL, SPR_IMG_REMOVE, SPR_IMG_SUBSIDIES, SPR_IMG_SHOW_COUNTOURS, SPR_IMG_SHOW_VEHICLES, SPR_IMG_SIGN, SPR_IMG_COMPANY_FINANCE,
		};
		static const MetroSpriteId own[MUR_COUNT] = {
			MetroSpriteId::IconMetroAuto, MetroSpriteId::IconMetroDepot, MetroSpriteId::IconMetroEntrance, MetroSpriteId::IconMetroPlatform, MetroSpriteId::IconMetroSignals, MetroSpriteId::IconMetroIncline,
			MetroSpriteId::IconMetroTransformer, MetroSpriteId::End, MetroSpriteId::IconMetroUpgrade, MetroSpriteId::IconMetroView, MetroSpriteId::IconMetroBlocked, MetroSpriteId::IconMetroSidewalk, MetroSpriteId::IconMetroMall,
		};
		if (own[row] == MetroSpriteId::End) return sprites[row];
		return MetroSprite(own[row], sprites[row]);
	}

	std::string GetRowText(int row, bool &available) const override
	{
		available = IsMetroLayerAvailable(this->Layer());
		switch (row) {
			case MUR_VIEW:
				available = true;
				return GetString(_metro_underground_view ? STR_METRO_UNDERGROUND_ROW_VIEW_UNDER : STR_METRO_UNDERGROUND_ROW_VIEW_SURFACE);
			case MUR_BLOCKED: available = true; return GetString(STR_METRO_UNDERGROUND_ROW_BLOCKED);
			case MUR_LINE: return GetString(STR_METRO_UNDERGROUND_ROW_LINE, GetUndergroundPiecePrice(this->Layer()));
			case MUR_INCLINE:
				if (this->Layer() >= METRO_LAYER_COUNT) {
					available = false;
					return GetString(STR_METRO_UNDERGROUND_ROW_INCLINE_NONE);
				}
				return GetString(STR_METRO_UNDERGROUND_ROW_INCLINE, _metro_layer_specs[this->Layer() - 1].name, _metro_layer_specs[this->Layer()].name);
			case MUR_STATION: return GetString(STR_METRO_UNDERGROUND_ROW_STATION);
			case MUR_TRANSFORMER:
				available = IsMetroLayerAvailable(1);
				return GetString(STR_METRO_UNDERGROUND_ROW_TRANSFORMER, GetUndergroundPiecePrice(1) * METRO_TRANSFORMER_COST_FACTOR);
			case MUR_DEPOT: return GetString(STR_METRO_UNDERGROUND_ROW_DEPOT);
			case MUR_SIGNALS: return GetString(STR_METRO_UNDERGROUND_ROW_SIGNALS);
			case MUR_REMOVE: available = true; return GetString(STR_METRO_UNDERGROUND_ROW_REMOVE);
			case MUR_ENTRANCE: return GetString(STR_METRO_UNDERGROUND_ROW_ENTRANCE, _price[Price::BuildRail] * METRO_ENTRANCE_COST_FACTOR);
			case MUR_EXTRA_ENTRANCE: return GetString(STR_METRO_UNDERGROUND_ROW_EXTRA_ENTRANCE, _price[Price::BuildRail] * METRO_ENTRANCE_COST_FACTOR, _price[Price::BuildRail] * METRO_ENTRANCE_COST_FACTOR * 5);
			case MUR_UPGRADE: available = true; return GetString(STR_METRO_UNDERGROUND_ROW_UPGRADE);
			case MUR_MALLS: available = true; return GetString(STR_METRO_UNDERGROUND_ROW_MALLS);
			default: NOT_REACHED();
		}
	}

	bool Click(Window *w, int row) override
	{
		if (row < 0 || row >= MUR_COUNT) return false;
		if (row == MUR_VIEW) {
			MetroToggleUndergroundView();
			return this->selected >= 0;
		}
		if (row == MUR_BLOCKED) {
			_metro_show_blocked = !_metro_show_blocked;
			if (_metro_show_blocked && !_metro_underground_view) MetroToggleUndergroundView();
			MarkWholeScreenDirty();
			return this->selected >= 0;
		}
		if (row == MUR_MALLS) {
			ShowMetroMallsWindow();
			return this->selected >= 0;
		}
		if (row != MUR_EXTRA_ENTRANCE) return this->selected >= 0; // The toolbar does the others.
		if (this->selected == row) {
			ResetObjectToPlace();
			return false;
		}
		SetObjectToPlaceWnd(SPR_CURSOR_TRANSMITTER, PAL_NONE, HT_RECT, w);
		this->selected = row;
		return true;
	}

	void PlaceObject(TileIndex tile) override
	{
		if (this->selected == MUR_EXTRA_ENTRANCE) Command<Commands::MetroBuildExtraEntrance>::Post(STR_METRO_UNDERGROUND_ERR_CANT_ENTRANCE, tile, _ctrl_pressed);
	}

	bool PlaceMouseUp(ViewportDragDropSelectionProcess, TileIndex, TileIndex) override { return false; }
};

std::unique_ptr<MetroLevelTools> MetroMakeUndergroundTools()
{
	return std::make_unique<MetroUndergroundTools>();
}

void ShowMetroUndergroundToolbar()
{
	uint8_t layer = _metro_underground_view_layer;
	if (layer < 1 || layer > METRO_LAYER_COUNT || !IsMetroLayerAvailable(layer)) layer = 1;
	ShowRailToolbarAtMetroLevel(_last_built_railtype, -static_cast<int>(layer));
}

/* ---------------------------------------------------------------------------------------------- */
/* Console                                                                                        */
/* ---------------------------------------------------------------------------------------------- */

static CompanyID GetConsoleCompany()
{
	if (Company::IsValidID(_local_company)) return _local_company;
	for (const Company *c : Company::Iterate()) return c->index;
	return CompanyID::Invalid();
}

static std::optional<TileIndex> ParseConsoleTile(std::string_view x, std::string_view y)
{
	auto tx = ParseInteger<uint>(x);
	auto ty = ParseInteger<uint>(y);
	if (!tx.has_value() || !ty.has_value() || *tx >= Map::SizeX() || *ty >= Map::SizeY()) return std::nullopt;
	return TileXY(*tx, *ty);
}

template <Commands Tcmd, typename... Targs>
static void ConsoleCommand(TileIndex tile, Targs... args)
{
	Backup<CompanyID> cur_company(_current_company, GetConsoleCompany(), FILE_LINE);
	CommandCost ret = Command<Tcmd>::Do(DoCommandFlag::Execute, tile, args...);
	cur_company.Restore();
	if (ret.Failed()) {
		IConsolePrint(CC_ERROR, "Failed: {}", GetString(ret.GetErrorMessage()));
	} else {
		IConsolePrint(CC_INFO, "Done, cost {}.", ret.GetCost());
	}
}

/** For tests: a car of the newest series for the layer behind the train in the depot (the underground is in the map). */
static void MetroTestAddCar(CompanyID company, uint layer, TileIndex depot, VehicleID head)
{
	EngineID car = MetroFindTrainEngine(company, layer, true);
	if (car == EngineID::Invalid()) return;
	CommandCost c = Command<Commands::BuildVehicle>::Do(DoCommandFlag::Execute, depot, car, true, INVALID_CARGO, ClientID::Invalid);
	std::optional<VehicleID> wagon = c.GetResultData<VehicleID>();
	if (c.Failed() || !wagon.has_value()) return;
	const Vehicle *v = Vehicle::GetIfValid(head);
	if (v == nullptr || Vehicle::GetIfValid(*wagon) == nullptr || Vehicle::Get(*wagon)->First() == v) return;
	Command<Commands::MoveRailVehicle>::Do(DoCommandFlag::Execute, *wagon, v->Last()->index, MoveRailVehicleFlags::None);
}

bool ConMetroUnderground(std::span<std::string_view> argv)
{
	if (argv.size() < 2) {
		IConsolePrint(CC_HELP, "Metro mod underground. Usage: metro_underground layers | rocks <layer> | info <x> <y> | line <x1> <y1> <x2> <y2> <layer 1-3> | remove <x1> <y1> <x2> <y2> <layer> | corner <x> <y> <layer> <0-3> | incline <x1> <y1> <x2> <y2> <upper layer 1-2> | depot <x> <y> <layer> <dir 0-3> [remove] | engines | levels | heat [filter <0-4> <0-1> | mode <0-16> | route <vehicle>|off] | malls | mall <station> <size 1-3, 0 close> | mallwindow | upgrade <x> <y> | extraentrance <x> <y> [remove] | testtrain <x> <y> <layer> | transformer <x> <y> <dir 0-3> | trains | entrance <x> <y> | view <0-3> | window | count");
		return true;
	}
	std::string_view cmd = argv[1];
	if (cmd == "layers") {
		IConsolePrint(CC_DEFAULT, "first engines: electric {}, monorail {}, maglev {}", GetRailTypeFirstYear(RAILTYPE_LABEL_ELECTRIC, -1), GetRailTypeFirstYear(RAILTYPE_LABEL_MONO, -1), GetRailTypeFirstYear(RAILTYPE_LABEL_MAGLEV, -1));
		for (uint layer = 1; layer <= METRO_LAYER_COUNT; layer++) {
			IConsolePrint(CC_DEFAULT, "layer -{}: opens {}, {}", layer, GetMetroLayerYear(layer), IsMetroLayerAvailable(layer) ? "open" : "closed");
		}
		return true;
	}
	if (cmd == "rocks" && argv.size() > 2) {
		/* Deposits of a layer: tiles, the first place and the price there. */
		auto layer = ParseInteger(argv[2]);
		if (!layer.has_value() || *layer < 1 || *layer > METRO_LAYER_COUNT) return true;
		std::array<uint, std::size(_metro_rock_specs)> tiles{};
		std::array<TileIndex, std::size(_metro_rock_specs)> first{};
		for (TileIndex t(0); t < Map::Size(); t++) {
			MetroRock rock = GetMetroRock(t, *layer);
			if (rock != MetroRock::None && tiles[to_underlying(rock)]++ == 0) first[to_underlying(rock)] = t;
		}
		IConsolePrint(CC_DEFAULT, "ordinary earth of layer {}: {} per piece", *layer, static_cast<int64_t>(GetUndergroundPiecePrice(*layer)));
		for (size_t i = 0; i < tiles.size(); i++) {
			if (tiles[i] == 0) continue;
			IConsolePrint(CC_DEFAULT, "{}: {} tiles, first at ({}, {}), {} per piece", GetString(_metro_rock_specs[i].name), tiles[i], TileX(first[i]), TileY(first[i]), static_cast<int64_t>(GetUndergroundPiecePriceAt(first[i], *layer)));
		}
		return true;
	}
	if (cmd == "count") {
		uint counts[METRO_LAYER_COUNT + 1] = {};
		uint inclines = 0;
		for (const auto &[key, ut] : _metro_underground) {
			counts[key & 3] += CountBits(ut.tracks);
			if (ut.IsIncline()) inclines++;
		}
		IConsolePrint(CC_DEFAULT, "track pieces: -1 {}, -2 {}, -3 {}; incline tiles {}; entrances {}", counts[1], counts[2], counts[3], inclines, Object::GetTypeCount(OBJECT_METRO_ENTRANCE));
		return true;
	}
	if (cmd == "window") {
		ShowMetroUndergroundToolbar();
		return true;
	}
	if (cmd == "view" && argv.size() > 2) {
		uint layer = std::min<uint>(ParseInteger<uint>(argv[2]).value_or(0), METRO_LAYER_COUNT);
		if (layer == 0) {
			if (_metro_underground_view) MetroToggleUndergroundView();
		} else {
			_metro_underground_view_layer = static_cast<uint8_t>(layer);
			if (!_metro_underground_view) MetroToggleUndergroundView();
			MarkWholeScreenDirty();
		}
		return true;
	}
	if (cmd == "depot" && argv.size() > 5) {
		auto t = ParseConsoleTile(argv[2], argv[3]);
		if (!t.has_value()) return false;
		uint8_t layer = static_cast<uint8_t>(ParseInteger<uint>(argv[4]).value_or(0));
		DiagDirection dir = static_cast<DiagDirection>(std::min<uint>(ParseInteger<uint>(argv[5]).value_or(0), 3));
		ConsoleCommand<Commands::MetroBuildUndergroundDepot>(*t, layer, dir, argv.size() > 6 && argv[6] == "remove");
		return true;
	}
	if (cmd == "testextra" && argv.size() > 2) {
		/* For tests: an entrance on the first road tile and one in the first house near the platforms of the station. */
		auto id = ParseInteger<uint>(argv[2]);
		const Station *st = id.has_value() ? Station::GetIfValid(StationID(*id)) : nullptr;
		CompanyID company = GetConsoleCompany();
		if (st == nullptr || company == CompanyID::Invalid() || st->train_station.IsEmpty()) return false;
		Backup<CompanyID> cur_company(_current_company, company, FILE_LINE);
		TileArea around = st->train_station;
		around.Expand(METRO_ENTRANCE_PLATFORM_RADIUS);
		bool road = false, house = false;
		for (TileIndex t : around) {
			bool is_road = IsTileType(t, TileType::Road);
			bool is_house = IsTileType(t, TileType::House);
			if ((is_road && road) || (is_house && house) || (!is_road && !is_house)) continue;
			CommandCost ret = Command<Commands::MetroBuildExtraEntrance>::Do(DoCommandFlag::Execute, t, false);
			IConsolePrint(ret.Succeeded() ? CC_INFO : CC_ERROR, "{} entrance at ({}, {}): {}", is_road ? "sidewalk" : "basement", TileX(t), TileY(t), ret.Succeeded() ? "ok" : GetString(ret.GetErrorMessage()));
			if (ret.Succeeded()) (is_road ? road : house) = true;
			if (road && house) break;
		}
		cur_company.Restore();
		return true;
	}
	if (cmd == "testmoney" && argv.size() > 2) {
		/* For tests (single player): add money to the console company. */
		Company *c = Company::GetIfValid(GetConsoleCompany());
		auto amount = ParseInteger<int64_t>(argv[2]);
		if (c == nullptr || !amount.has_value()) return false;
		c->money += *amount;
		IConsolePrint(CC_INFO, "money now {}", c->money);
		return true;
	}
	if (cmd == "testclear" && argv.size() > 3) {
		/* For tests: demolish the tile as the console company (like the bulldozer). */
		auto t = ParseConsoleTile(argv[2], argv[3]);
		if (!t.has_value()) return false;
		ConsoleCommand<Commands::LandscapeClear>(*t);
		return true;
	}
	if (cmd == "heat") {
		/* heat [filter <transport 0-4> <period 0-1> | mode <0-16> | route <vehicle>|off | show] */
		std::vector<std::string_view> args(argv.begin() + 2, argv.end());
		if (!args.empty() && args[0] == "show") {
			MetroShowHeatSmallMap();
			return true;
		}
		MetroHeatConsole(args);
		return true;
	}
	if (cmd == "malls") {
		MetroMallsConsoleList();
		return true;
	}
	if (cmd == "mall" && argv.size() > 3) {
		/* mall <station> <size 1-3, 0 = close> */
		auto id = ParseInteger<uint>(argv[2]);
		auto size = ParseInteger<uint>(argv[3]);
		CompanyID company = GetConsoleCompany();
		if (!id.has_value() || !size.has_value() || company == CompanyID::Invalid()) return false;
		Backup<CompanyID> cur_company(_current_company, company, FILE_LINE);
		CommandCost ret = Command<Commands::MetroBuildMall>::Do(DoCommandFlag::Execute, StationID(*id), static_cast<uint8_t>(*size));
		cur_company.Restore();
		IConsolePrint(ret.Succeeded() ? CC_INFO : CC_ERROR, "{}", ret.Succeeded() ? fmt::format("Done, cost {}.", ret.GetCost()) : GetString(ret.GetErrorMessage()));
		return true;
	}
	if (cmd == "mallwindow") {
		ShowMetroMallsWindow();
		return true;
	}
	if (cmd == "levels") {
		MetroStationsConsoleList();
		return true;
	}
	if (cmd == "upgrade" && argv.size() > 2) {
		/* upgrade <x> <y> or upgrade <station>: the corner of its platforms. */
		std::optional<TileIndex> t;
		if (argv.size() > 3) {
			t = ParseConsoleTile(argv[2], argv[3]);
		} else if (auto id = ParseInteger<uint>(argv[2]); id.has_value() && Station::IsValidID(StationID(*id))) {
			t = Station::Get(StationID(*id))->train_station.tile;
		}
		if (!t.has_value()) return false;
		ConsoleCommand<Commands::MetroUpgradeStation>(*t);
		return true;
	}
	if (cmd == "extraentrance" && argv.size() > 3) {
		auto t = ParseConsoleTile(argv[2], argv[3]);
		if (!t.has_value()) return false;
		ConsoleCommand<Commands::MetroBuildExtraEntrance>(*t, argv.size() > 4 && argv[4] == "remove");
		return true;
	}
	if (cmd == "engines") {
		MetroListTrainEngines(GetConsoleCompany());
		return true;
	}
	if (cmd == "testtrain" && argv.size() > 4) {
		/* For tests: a straight line of 12 tiles along X on the layer from (x, y), a depot at x-1 and a running train. */
		auto start = ParseConsoleTile(argv[2], argv[3]);
		if (!start.has_value()) return false;
		uint8_t layer = static_cast<uint8_t>(ParseInteger<uint>(argv[4]).value_or(1));
		CompanyID company = GetConsoleCompany();
		EngineID engine = company == CompanyID::Invalid() ? EngineID::Invalid() : MetroFindTrainEngine(company, layer, false);
		if (argv.size() > 5) engine = EngineID(static_cast<uint16_t>(ParseInteger<uint>(argv[5]).value_or(0))); // A train of a NewGRF set.
		if (engine == EngineID::Invalid()) {
			IConsolePrint(CC_ERROR, "No company or no metro train for the layer.");
			return true;
		}
		TileIndex a = *start;
		TileIndex b = TileAddWrap(a, 11, 0);
		TileIndex depot = TileAddWrap(a, -1, 0);
		if (b == INVALID_TILE || depot == INVALID_TILE) return false;
		Backup<CompanyID> cur_company(_current_company, company, FILE_LINE);
		DoCommandFlags exec{DoCommandFlag::Execute, DoCommandFlag::Bankrupt};
		CommandCost ret = Command<Commands::MetroBuildUndergroundTrack>::Do(exec, b, a, layer, TRACK_X, false);
		if (ret.Succeeded()) ret = Command<Commands::MetroBuildUndergroundDepot>::Do(exec, depot, layer, DiagDirection::SW, false);
		std::optional<VehicleID> vehicle;
		if (ret.Succeeded()) {
			MetroUndergroundScope scope;
			ret = Command<Commands::BuildVehicle>::Do(DoCommandFlag::Execute, depot, engine, true, INVALID_CARGO, ClientID::Invalid);
			vehicle = ret.GetResultData<VehicleID>();
			if (ret.Succeeded() && vehicle.has_value()) MetroTestAddCar(company, layer, depot, *vehicle);
		}
		if (ret.Succeeded() && vehicle.has_value()) ret = Command<Commands::StartStopVehicle>::Do(DoCommandFlag::Execute, *vehicle, false);
		cur_company.Restore();
		if (ret.Failed()) {
			IConsolePrint(CC_ERROR, "Failed: {}", GetString(ret.GetErrorMessage()));
		} else {
			IConsolePrint(CC_INFO, "Underground train {} on layer -{} from ({}, {}) to ({}, {}), depot ({}, {}).", vehicle.value_or(VehicleID::Invalid()), layer, TileX(a), TileY(a), TileX(b), TileY(b), TileX(depot), TileY(depot));
		}
		return true;
	}
	if (cmd == "testline" && argv.size() > 3) {
		/* For tests: under a town, a row with a depot, track, a platform of 5 tiles, track, an entrance near the platform and a running train. */
		auto id = ParseInteger<uint>(argv[2]);
		const Town *town = id.has_value() ? Town::GetIfValid(*id) : nullptr;
		uint8_t layer = static_cast<uint8_t>(ParseInteger<uint>(argv[3]).value_or(1));
		CompanyID company = GetConsoleCompany();
		if (town == nullptr || company == CompanyID::Invalid()) return false;
		bool two = argv.size() > 4 && argv[4] == "two"; // A second platform at the far end (x0+16..x0+20): real traffic between two stations.
		EngineID engine = MetroFindTrainEngine(company, layer, false);
		if (engine == EngineID::Invalid()) {
			IConsolePrint(CC_ERROR, "No metro train for the layer.");
			return true;
		}
		Backup<CompanyID> cur_company(_current_company, company, FILE_LINE);
		DoCommandFlags test{DoCommandFlag::Bankrupt};
		DoCommandFlags exec{DoCommandFlag::Execute, DoCommandFlag::Bankrupt};
		bool done = false;
		for (int dy = -6; dy <= 6 && !done; dy++) {
			for (int dx = -12; dx <= -4 && !done; dx++) {
				TileIndex x0 = TileAddWrap(town->xy, dx, dy);
				if (x0 == INVALID_TILE || TileAddWrap(x0, 16, 0) == INVALID_TILE) continue;
				auto t = [&](int i) { return TileAddWrap(x0, i, 0); };
				/* An entrance place within 3 tiles of the platform (x0+5..x0+9). */
				TileIndex entrance = INVALID_TILE;
				for (TileIndex e : SpiralTileSequence(t(7), 7)) {
					if (Command<Commands::MetroBuildEntrance>::Do(test, e, layer).Succeeded()) {
						entrance = e;
						break;
					}
				}
				if (entrance == INVALID_TILE) continue;
				TileIndex entrance2 = INVALID_TILE;
				if (two) {
					if (TileAddWrap(x0, 22, 0) == INVALID_TILE) continue;
					for (TileIndex e : SpiralTileSequence(t(18), 7)) {
						if (DistanceManhattan(e, entrance) > 1 && Command<Commands::MetroBuildEntrance>::Do(test, e, layer).Succeeded()) {
							entrance2 = e;
							break;
						}
					}
					if (entrance2 == INVALID_TILE) continue;
					/* The far platform needs flat ground over it, like the first (vanilla station rules at the surface height). */
					bool flat = true;
					for (int i = 5; i <= 20 && flat; i++) flat = GetTileSlope(t(i)) == SLOPE_FLAT && GetTileZ(t(i)) == GetTileZ(t(5));
					if (!flat) continue;
				}
				if (Command<Commands::MetroBuildUndergroundTrack>::Do(test, t(4), t(0), layer, TRACK_X, false).Failed()) continue;
				if (Command<Commands::MetroBuildUndergroundTrack>::Do(test, t(15), t(10), layer, TRACK_X, false).Failed()) continue;
				if (Command<Commands::MetroBuildUndergroundDepot>::Do(test, t(-1), layer, DiagDirection::SW, false).Failed()) continue;
				bool ok = Command<Commands::MetroBuildEntrance>::Do(exec, entrance, layer).Succeeded();
				CommandCost ret = Command<Commands::MetroBuildUndergroundStation>::Do(exec, t(5), layer, Axis::X, 1, 5, StationID::Invalid());
				if (ret.Failed()) {
					IConsolePrint(CC_ERROR, "platform at ({}, {}): {}", TileX(t(5)), TileY(t(5)), GetString(ret.GetErrorMessage()));
					continue;
				}
				ok &= Command<Commands::MetroBuildUndergroundTrack>::Do(exec, t(4), t(0), layer, TRACK_X, false).Succeeded();
				ok &= Command<Commands::MetroBuildUndergroundTrack>::Do(exec, t(15), t(10), layer, TRACK_X, false).Succeeded();
				ok &= Command<Commands::MetroBuildUndergroundDepot>::Do(exec, t(-1), layer, DiagDirection::SW, false).Succeeded();
				if (two && ok) {
					ok &= Command<Commands::MetroBuildEntrance>::Do(exec, entrance2, layer).Succeeded();
					CommandCost ret2 = Command<Commands::MetroBuildUndergroundStation>::Do(exec, t(16), layer, Axis::X, 1, 5, StationID::Invalid());
					if (ret2.Failed()) IConsolePrint(CC_ERROR, "second platform: {}", GetString(ret2.GetErrorMessage()));
					ok &= ret2.Succeeded();
				}
				std::optional<VehicleID> vehicle;
				if (ok) {
					MetroUndergroundScope scope;
					CommandCost v = Command<Commands::BuildVehicle>::Do(DoCommandFlag::Execute, t(-1), engine, true, INVALID_CARGO, ClientID::Invalid);
					vehicle = v.GetResultData<VehicleID>();
					ok = v.Succeeded() && vehicle.has_value();
					if (ok) MetroTestAddCar(company, layer, t(-1), *vehicle);
				}
				if (ok) ok = Command<Commands::StartStopVehicle>::Do(DoCommandFlag::Execute, *vehicle, false).Succeeded();
				IConsolePrint(ok ? CC_INFO : CC_ERROR, "test line on layer -{} from ({}, {}), platform ({}, {})..({}, {}), entrance ({}, {}), train {}: {}", layer, TileX(t(0)), TileY(t(0)),
						TileX(t(5)), TileY(t(5)), TileX(t(9)), TileY(t(9)), TileX(entrance), TileY(entrance), vehicle.value_or(VehicleID::Invalid()), ok ? "ok" : "failed");
				done = true;
			}
		}
		cur_company.Restore();
		if (!done) IConsolePrint(CC_ERROR, "No place found.");
		return true;
	}
	if (cmd == "station" && argv.size() > 6) {
		auto a = ParseConsoleTile(argv[2], argv[3]);
		auto b = ParseConsoleTile(argv[4], argv[5]);
		if (!a.has_value() || !b.has_value()) return false;
		TileArea area(*a, *b);
		Axis axis = area.w >= area.h ? Axis::X : Axis::Y;
		ConsoleCommand<Commands::MetroBuildUndergroundStation>(area.tile, static_cast<uint8_t>(ParseInteger<uint>(argv[6]).value_or(0)), axis,
				static_cast<uint8_t>(std::min(area.w, area.h)), static_cast<uint8_t>(std::max(area.w, area.h)), StationID::Invalid());
		return true;
	}
	if (cmd == "stations") {
		for (const Station *st : Station::Iterate()) {
			if (!MetroStationIsUnderground(st)) continue;
			uint waiting = 0;
			for (const GoodsEntry &ge : st->goods) waiting += ge.CargoTotalCount();
			uint catchment = 0;
			BitmapTileIterator it(st->catchment_tiles);
			for (TileIndex c = it; c != INVALID_TILE; c = ++it) catchment++;
			IConsolePrint(CC_DEFAULT, "station {} '{}' platforms at ({}, {}) {}x{}, cargo waiting {}, catchment {} tiles", st->index, GetString(STR_STATION_NAME, st->index), TileX(st->train_station.tile), TileY(st->train_station.tile),
					st->train_station.w, st->train_station.h, waiting, catchment);
		}
		return true;
	}
	if (cmd == "testtransformer" && argv.size() > 3) {
		/* For tests: on a free flat row from (x, y) southwards: surface depot and track, a transformer, metro on -1 and a train from the surface depot. */
		auto start = ParseConsoleTile(argv[2], argv[3]);
		CompanyID company = GetConsoleCompany();
		if (!start.has_value() || company == CompanyID::Invalid()) return false;
		const RailType rt = argv.size() > 4 && argv[4] == "electric" ? RAILTYPE_ELECTRIC : RAILTYPE_RAIL;
		const Engine *engine = nullptr;
		for (const Engine *e : Engine::IterateType(VehicleType::Train)) {
			if (IsEngineBuildable(e->index, VehicleType::Train, company) && e->VehInfo<RailVehicleInfo>().power != 0 && e->VehInfo<RailVehicleInfo>().railtypes.Test(rt) && (rt == RAILTYPE_RAIL || !e->VehInfo<RailVehicleInfo>().railtypes.Test(RAILTYPE_RAIL))) {
				engine = e;
				break;
			}
		}
		if (engine == nullptr) return false;
		Backup<CompanyID> cur_company(_current_company, company, FILE_LINE);
		DoCommandFlags exec{DoCommandFlag::Execute, DoCommandFlag::Bankrupt};
		bool done = false;
		for (uint row = 0; row < 60 && !done; row++) {
			TileIndex x0 = TileAddWrap(*start, 0, row);
			if (x0 == INVALID_TILE || TileAddWrap(x0, 16, 0) == INVALID_TILE || TileAddWrap(x0, -1, 0) == INVALID_TILE) continue;
			auto t = [&](int i) { return TileAddWrap(x0, i, 0); };
			bool free = true;
			for (int i = -1; i <= 16 && free; i++) free = IsTileType(t(i), TileType::Clear) && GetTileSlope(t(i)) == SLOPE_FLAT && GetTileZ(t(i)) == GetTileZ(x0);
			if (!free) continue;
			CommandCost ret = Command<Commands::BuildRailDepot>::Do(exec, t(-1), rt, DiagDirection::SW);
			if (ret.Succeeded()) ret = Command<Commands::BuildRailLong>::Do(exec, t(4), t(0), rt, TRACK_X, BuildRailTrackFlags{}, true);
			if (ret.Succeeded()) ret = Command<Commands::MetroBuildTransformer>::Do(exec, t(5), DiagDirection::NE);
			if (ret.Succeeded()) ret = Command<Commands::MetroBuildUndergroundTrack>::Do(exec, t(16), t(6), 1, TRACK_X, false);
			std::optional<VehicleID> vehicle;
			if (ret.Succeeded()) {
				ret = Command<Commands::BuildVehicle>::Do(DoCommandFlag::Execute, t(-1), engine->index, true, INVALID_CARGO, ClientID::Invalid);
				vehicle = ret.GetResultData<VehicleID>();
			}
			if (ret.Succeeded() && vehicle.has_value()) ret = Command<Commands::StartStopVehicle>::Do(DoCommandFlag::Execute, *vehicle, false);
			IConsolePrint(ret.Succeeded() ? CC_INFO : CC_ERROR, "transformer test at ({}, {}): surface ({}, {})..({}, {}), transformer ({}, {}), metro to ({}, {}), train {}: {}", TileX(x0), TileY(x0),
					TileX(t(0)), TileY(t(0)), TileX(t(4)), TileY(t(4)), TileX(t(5)), TileY(t(5)), TileX(t(16)), TileY(t(16)), vehicle.value_or(VehicleID::Invalid()),
					ret.Succeeded() ? "ok" : GetString(ret.GetErrorMessage()));
			done = true;
		}
		cur_company.Restore();
		if (!done) IConsolePrint(CC_ERROR, "No free row.");
		return true;
	}
	if (cmd == "transformer" && argv.size() > 4) {
		auto t = ParseConsoleTile(argv[2], argv[3]);
		if (!t.has_value()) return false;
		ConsoleCommand<Commands::MetroBuildTransformer>(*t, static_cast<DiagDirection>(std::min<uint>(ParseInteger<uint>(argv[4]).value_or(0), 3)));
		return true;
	}
	if (cmd == "click" && argv.size() > 3) {
		auto t = ParseConsoleTile(argv[2], argv[3]);
		if (!t.has_value()) return false;
		IConsolePrint(CC_DEFAULT, "click handled: {}", ClickTile(*t) ? "yes" : "no");
		return true;
	}
	if (cmd == "recatch") {
		for (Station *st : Station::Iterate()) {
			if (MetroStationIsUnderground(st)) st->RecomputeCatchment();
		}
		return true;
	}
	if (cmd == "above") {
		/* For tests: vehicles on tiles with metro under them; all but the trains of the metro must be seen on the surface. */
		uint count = 0, seen = 0, trains = 0;
		for (const Vehicle *v : Vehicle::Iterate()) {
			if (v->type == VehicleType::Effect || !IsMetroOverlayTile(v->tile)) continue;
			if (v->type == VehicleType::Train) {
				trains++;
				continue;
			}
			count++;
			if (MetroIsVehicleShown(v) != _metro_underground_view) seen++;
			if (count <= 5) IConsolePrint(CC_DEFAULT, "vehicle {} at ({}, {})", v->index, TileX(v->tile), TileY(v->tile));
		}
		IConsolePrint(seen == count ? CC_INFO : CC_ERROR, "above the metro: {} vehicles, right: {}; parts of trains under the ground: {}", count, seen, trains);
		return true;
	}
	if (cmd == "trains") {
		for (const Train *v : Train::IterateFrontOnly()) {
			uint cars = 0, capacity = 0, load = 0;
			for (const Train *u = v; u != nullptr; u = u->Next()) {
				cars++;
				capacity += u->cargo_cap;
				load += u->cargo.StoredCount();
			}
			IConsolePrint(CC_DEFAULT, "train {} '{}' at ({}, {}) speed {} {}{}{}, {} cars, power {} hp, capacity {}", v->index, GetString(Engine::Get(v->engine_type)->info.string_id), TileX(v->tile), TileY(v->tile),
					v->cur_speed, IsMetroOverlayTile(v->tile) ? "underground" : "surface", v->IsInDepot() ? ", in depot" : "", v->IsStoppedInDepot() ? " (stopped)" : "", cars,
					v->gcache.cached_power, capacity);
			IConsolePrint(CC_DEFAULT, "  load {}, orders {}, current order type {}, last station {}", load, v->GetNumOrders(), to_underlying(v->current_order.GetType()), v->last_station_visited);
		}
		IConsolePrint(CC_DEFAULT, "underground map tiles: {}", _metro_overlay.size());
		return true;
	}
	if (cmd == "incline" && argv.size() > 6) {
		auto a = ParseConsoleTile(argv[2], argv[3]);
		auto b = ParseConsoleTile(argv[4], argv[5]);
		if (!a.has_value() || !b.has_value()) return false;
		ConsoleCommand<Commands::MetroBuildIncline>(*b, *a, static_cast<uint8_t>(ParseInteger<uint>(argv[6]).value_or(0)));
		return true;
	}
	if (cmd == "info" && argv.size() > 3) {
		auto t = ParseConsoleTile(argv[2], argv[3]);
		if (!t.has_value()) return false;
		for (uint layer = 1; layer <= METRO_LAYER_COUNT; layer++) {
			const MetroUndergroundTile *ut = GetMetroUndergroundTile(*t, layer);
			CommandCost surface = MetroCheckUndergroundSurface(*t, layer);
			IConsolePrint(CC_DEFAULT, "layer -{}: tracks {:02x}, incline {:02x}, owner {}, may build here: {}", layer, ut != nullptr ? ut->tracks : 0, ut != nullptr ? ut->incline : 0, ut != nullptr ? ut->owner : 0xFF,
					surface.Succeeded() ? "yes" : GetString(surface.GetErrorMessage()));
		}
		return true;
	}
	if (cmd == "entrance" && argv.size() > 3) {
		auto t = ParseConsoleTile(argv[2], argv[3]);
		if (!t.has_value()) return false;
		ConsoleCommand<Commands::MetroBuildEntrance>(*t, static_cast<uint8_t>(1));
		return true;
	}
	if (cmd == "corner" && argv.size() > 5) {
		auto t = ParseConsoleTile(argv[2], argv[3]);
		if (!t.has_value()) return false;
		uint8_t layer = static_cast<uint8_t>(ParseInteger<uint>(argv[4]).value_or(0));
		uint corner = std::min<uint>(ParseInteger<uint>(argv[5]).value_or(0), 3);
		ConsoleCommand<Commands::MetroBuildUndergroundTrack>(*t, *t, layer, _metro_corner_tracks[corner], false);
		return true;
	}
	if (cmd == "clear" && argv.size() > 6) {
		auto a = ParseConsoleTile(argv[2], argv[3]);
		auto b = ParseConsoleTile(argv[4], argv[5]);
		if (!a.has_value() || !b.has_value()) return false;
		ConsoleCommand<Commands::MetroClearUnderground>(*b, *a, static_cast<uint8_t>(ParseInteger<uint>(argv[6]).value_or(1)), false);
		return true;
	}
	if ((cmd == "line" || cmd == "remove") && argv.size() > 6) {
		auto a = ParseConsoleTile(argv[2], argv[3]);
		auto b = ParseConsoleTile(argv[4], argv[5]);
		if (!a.has_value() || !b.has_value()) return false;
		uint8_t layer = static_cast<uint8_t>(ParseInteger<uint>(argv[6]).value_or(0));
		Track track = TileY(*a) == TileY(*b) && *a != *b ? TRACK_X : TRACK_Y;
		if (argv.size() > 7) track = static_cast<Track>(ParseInteger<uint>(argv[7]).value_or(0)); // 0-5: x, y, upper, lower, left, right.
		ConsoleCommand<Commands::MetroBuildUndergroundTrack>(*b, *a, layer, track, cmd == "remove");
		return true;
	}
	return false;
}
