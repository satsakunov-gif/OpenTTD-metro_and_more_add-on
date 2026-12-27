/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/**
 * @file metro_places.cpp Metro mod: where the people and cars of a town go (visual, not saved).
 *
 * A town has homes (weighted by residents) and popular places (shops, offices, sights, the stadium, stations). Every way
 * has a popular place at one end, so the distances of all roads from such a place are worked out once (a flood along the
 * roads, #RoadField) and shared by everybody who goes there or comes from there; finding a way is then only a walk
 * downhill. At most one flood and one list of places are made per tick.
 */

#include "stdafx.h"
#include "metro_places.h"
#include "metro_city.h"
#include "metro_heatmap.h"
#include "metro_stations.h"
#include "cargotype.h"
#include "company_base.h"
#include "console_func.h"
#include "core/random_func.hpp"
#include "direction_func.h"
#include "house.h"
#include "map_func.h"
#include "object_base.h"
#include "object_map.h"
#include "road_map.h"
#include "road_func.h"
#include "station_base.h"
#include "station_map.h"
#include "strings_func.h"
#include "town.h"
#include "town_map.h"
#include "core/math_func.hpp"
#include "3rdparty/robin_hood/robin_hood.h"
#include "table/metro_traffic_tables.h"
#include "table/strings.h"

#include <algorithm>
#include <unordered_map>

#include "safeguards.h"

/** Distances along the roads from a popular place. */
struct RoadField {
	robin_hood::unordered_flat_map<uint32_t, uint8_t> distance; ///< Road tile -> tiles to go.
	uint32_t made = 0;
	uint32_t used = 0;
};

static std::unordered_map<uint32_t, RoadField> _road_fields;       ///< Road tile of the popular place -> distances.
static std::unordered_map<uint16_t, MetroTownPlaces> _town_places;
static uint32_t _places_clock = 0;    ///< Ticks since the reset.
static bool _field_made = false;      ///< A flood ran in this tick.
static bool _town_made = false;       ///< A list of places was made in this tick.

void MetroPlacesReset()
{
	_road_fields.clear();
	_town_places.clear();
	_places_clock = 0;
}

/** Once per tick: the next flood and list may be made, what nobody uses goes. */
void MetroPlacesTick()
{
	_places_clock++;
	_field_made = false;
	_town_made = false;
	if (_places_clock % 1024 != 0) return;
	std::erase_if(_road_fields, [](const auto &f) { return _places_clock - f.second.used > METRO_PLACES_FORGET_TICKS; });
	std::erase_if(_town_places, [](const auto &t) { return _places_clock - t.second.made > METRO_PLACES_FORGET_TICKS; });
}

/** Road bits of a plain road tile (no depots, stops, bridges), or ROAD_NONE. */
RoadBits MetroPlainRoadBits(TileIndex tile)
{
	if (!IsValidTile(tile) || !IsTileType(tile, TileType::Road) || !IsNormalRoadTile(tile)) return ROAD_NONE;
	return GetRoadBits(tile, RoadTramType::Road);
}

/** Whether the road continues from @p tile towards @p dir (both tiles have the matching half). */
bool MetroCanFollowRoad(TileIndex tile, DiagDirection dir)
{
	if ((MetroPlainRoadBits(tile) & DiagDirToRoadBits(dir)) == ROAD_NONE) return false;
	return (MetroPlainRoadBits(TileAddByDiagDir(tile, dir)) & DiagDirToRoadBits(ReverseDiagDir(dir))) != ROAD_NONE;
}

/** Work out the way from direction @p in to @p out, @p lane pixels to the right of the middle. */
static MetroTileWay MakeTileWay(DiagDirection in, DiagDirection out, int lane)
{
	const TileIndexDiffC d = TileIndexDiffCByDiagDir(in);
	const int rx = -d.y, ry = d.x; // To the right.
	const TileIndexDiffC o = TileIndexDiffCByDiagDir(out);
	MetroTileWay way;
	int turn = o.x * rx + o.y * ry;    // 1 to the right, -1 to the left, 0 straight on.
	int corner = in == out ? TILE_SIZE : TILE_SIZE / 2 - turn * lane; // Pixels up to the corner.
	way.length = static_cast<uint8_t>(in == out ? TILE_SIZE : 2 * corner);
	const Direction from = DiagDirToDir(in), to = DiagDirToDir(out);
	const Direction between = in == out ? from : ChangeDir(from, turn > 0 ? DirDiff::Right45 : DirDiff::Left45);
	int last_part = -1;
	for (int s = 0; s < way.length; s++) {
		const int before = std::min(s, corner), after = std::max(0, s - corner);
		int x = TILE_SIZE / 2 + rx * lane + d.x * (before - static_cast<int>(TILE_SIZE / 2)) + o.x * after;
		int y = TILE_SIZE / 2 + ry * lane + d.y * (before - static_cast<int>(TILE_SIZE / 2)) + o.y * after;
		/* The quarter by the way with the sharp corner; one pixel on, as the edge between two quarters has no own side. */
		const DiagDirection now = s < corner ? in : out;
		const TileIndexDiffC n = TileIndexDiffCByDiagDir(now);
		int part = (x + (n.x < 0 ? -1 : 0) >= 8 ? 1 : 0) | (y + (n.y < 0 ? -1 : 0) >= 8 ? 2 : 0);
		if (part != last_part && way.cell_count < way.cell_part.size()) {
			way.cell_start[way.cell_count] = static_cast<uint8_t>(s);
			way.cell_part[way.cell_count++] = static_cast<uint8_t>(part);
			last_part = part;
		}
		Direction dir = s < corner ? from : to;
		const int k = METRO_CARS_TURN_SMOOTHING;
		if (in != out && abs(s - corner) < k) {
			/* Round the corner. */
			int cut = (k - abs(s - corner)) / 2;
			x += (o.x - d.x) * cut;
			y += (o.y - d.y) * cut;
			dir = between;
		}
		way.steps[s] = {static_cast<int8_t>(x), static_cast<int8_t>(y), dir};
	}
	return way;
}

/** The way through a tile; in and out are not opposite. */
const MetroTileWay &MetroGetTileWay(DiagDirection in, DiagDirection out, MetroLane lane)
{
	static std::array<MetroTileWay, 64> ways;
	static bool made = false;
	if (!made) {
		made = true;
		static constexpr std::array<int, 4> offsets{-METRO_CARS_LANE_OFFSET, METRO_CARS_LANE_OFFSET, -METRO_PEDESTRIANS_SIDEWALK_OFFSET, METRO_PEDESTRIANS_SIDEWALK_OFFSET};
		for (uint i = 0; i < 64; i++) {
			DiagDirection a = static_cast<DiagDirection>(i & 3), b = static_cast<DiagDirection>((i >> 2) & 3);
			if (b != ReverseDiagDir(a)) ways[i] = MakeTileWay(a, b, offsets[i >> 4]);
		}
	}
	return ways[to_underlying(in) | (to_underlying(out) << 2) | (to_underlying(lane) << 4)];
}

/** Radius of the town in tiles. */
uint MetroTownRadius(const Town *t)
{
	return IntSqrt(t->cache.squared_town_zone_radius[to_underlying(HouseZone::TownEdge)]) + 2;
}

void MetroPlaceList::Add(MetroPlace place, uint weight)
{
	if (weight == 0) return;
	place.upto = this->Total() + weight;
	this->places.push_back(place);
}

/** A random place by weight, or nullptr. */
const MetroPlace *MetroPlaceList::Pick() const
{
	if (this->places.empty()) return nullptr;
	uint32_t r = InteractiveRandomRange(this->Total());
	return &*std::ranges::upper_bound(this->places, r, {}, &MetroPlace::upto);
}

/** A random place by weight, near ones preferred. */
const MetroPlace *MetroPlaceList::PickNear(TileIndex from) const
{
	const MetroPlace *best = nullptr;
	uint32_t sum = 0;
	for (uint i = 0; i < 4; i++) {
		const MetroPlace *p = this->Pick();
		if (p == nullptr || p->road == from) continue;
		uint32_t w = 1000 / (8 + DistanceManhattan(p->road, from));
		sum += w;
		if (InteractiveRandomRange(sum) < w) best = p;
	}
	return best;
}

/** Fill in the road at the door of a place; false if it has none. */
bool MetroPlaceAtRoad(MetroPlace &place)
{
	if (MetroPlainRoadBits(place.tile) != ROAD_NONE) {
		place.road = place.tile;
		place.side = DiagDirection::Invalid;
		return true;
	}
	for (DiagDirection dir : EnumRange(DiagDirection::End)) {
		TileIndex road = TileAddByDiagDir(place.tile, dir);
		if (MetroPlainRoadBits(road) == ROAD_NONE) continue;
		place.road = road;
		place.side = ReverseDiagDir(dir);
		return true;
	}
	return false;
}

/** Passengers a station handled last month. */
static uint StationPassengers(const Station *st)
{
	auto it = _metro_station_traffic.find(st->index.base());
	return it == _metro_station_traffic.end() ? 0 : it->second.history[0][0];
}

/** Whether a house accepts goods: shops and offices. */
static uint GoodsAcceptance(const HouseSpec *hs)
{
	uint goods = 0;
	for (uint i = 0; i < std::size(hs->accepts_cargo); i++) {
		if (IsValidCargoType(hs->accepts_cargo[i]) && IsCargoInClass(hs->accepts_cargo[i], CargoClass::Express) && !IsCargoInClass(hs->accepts_cargo[i], CargoClasses{CargoClass::Passengers, CargoClass::Mail})) goods += hs->cargo_acceptance[i];
	}
	return goods;
}

/** Make the list of the places of a town. */
static void MakeTownPlaces(const Town *t, MetroTownPlaces &tp)
{
	tp = {};
	tp.made = _places_clock;
	robin_hood::unordered_flat_set<uint32_t> known; ///< Houses of several tiles and stations already on the list.
	const TileIndex match = MetroCityGetMatchDayStadium(t->index);
	uint stadium_weight = 0;
	MetroPlace stadium;
	for (TileIndex tile : SpiralTileSequence(t->xy, 2 * MetroTownRadius(t) + 1)) {
		switch (GetTileType(tile)) {
			case TileType::Road:
				if (MetroPlainRoadBits(tile) != ROAD_NONE && GetTownIndex(tile) == t->index) tp.roads++;
				break;

			case TileType::House: {
				if (GetTownIndex(tile) != t->index) break;
				HouseID house = GetHouseType(tile);
				TileIndex north = tile + GetHouseNorthPart(house);
				if (known.contains(north.base())) break;
				MetroPlace place;
				place.tile = tile;
				if (!MetroPlaceAtRoad(place)) break;
				known.insert(north.base());
				const HouseSpec *hs = HouseSpec::Get(house);
				if (hs->building_flags.Test(BuildingFlag::IsStadium)) {
					place.kind = MetroPlaceKind::Stadium;
					stadium = place;
					stadium_weight = METRO_PLACES_STADIUM_WEIGHT;
				} else if (hs->building_flags.Test(BuildingFlag::IsChurch) || hs->population <= METRO_PLACES_SIGHT_POPULATION) {
					place.kind = MetroPlaceKind::Sight;
					tp.spots.Add(place, METRO_PLACES_SIGHT_WEIGHT);
				} else if (uint goods = GoodsAcceptance(hs); goods > 0) {
					place.kind = MetroPlaceKind::Business;
					tp.spots.Add(place, hs->population + goods * METRO_PLACES_GOODS_WEIGHT);
				} else {
					tp.homes.Add(place, hs->population);
				}
				break;
			}

			case TileType::Object: {
				if (GetObjectType(tile) != OBJECT_METRO_LANDMARK) break;
				MetroPlace place;
				place.tile = tile;
				place.kind = MetroPlaceKind::Sight;
				if (MetroPlaceAtRoad(place)) tp.spots.Add(place, METRO_PLACES_LANDMARK_WEIGHT);
				break;
			}

			case TileType::Station: {
				const Station *st = Station::GetIfValid(GetStationIndex(tile));
				if (st == nullptr || !Company::IsValidHumanID(st->owner) || known.contains(0x80000000 | st->index.base())) break;
				MetroPlace place;
				place.tile = tile;
				place.kind = MetroPlaceKind::Station;
				if (!MetroPlaceAtRoad(place)) break;
				known.insert(0x80000000 | st->index.base());
				tp.spots.Add(place, METRO_PLACES_STATION_WEIGHT + std::min<uint>(StationPassengers(st) / 2, METRO_PLACES_STATION_MAX_WEIGHT));
				break;
			}

			default: break;
		}
	}
	/* On the day of a match half of the town is on its way to the stadium. */
	if (stadium_weight != 0) tp.spots.Add(stadium, match != INVALID_TILE ? std::max<uint>(stadium_weight, tp.spots.Total() * METRO_MATCH_TO_STADIUM_PERCENT / std::max<uint>(1, 100 - METRO_MATCH_TO_STADIUM_PERCENT)) : stadium_weight);
}

/** The places of a town, or nullptr if they are not known yet (at most one town per tick is looked at). */
const MetroTownPlaces *MetroGetTownPlaces(const Town *t)
{
	auto it = _town_places.find(t->index.base());
	const bool known = it != _town_places.end();
	if (known && (_town_made || _places_clock - it->second.made < METRO_PLACES_REFRESH_TICKS)) return &it->second;
	if (_town_made) return nullptr;
	_town_made = true;
	MetroTownPlaces &tp = _town_places[t->index.base()];
	MakeTownPlaces(t, tp);
	return &tp;
}

/** The distances of the roads around a popular place, or nullptr if they are not known yet. */
static const RoadField *GetRoadField(TileIndex road)
{
	auto it = _road_fields.find(road.base());
	if (it != _road_fields.end() && (_field_made || _places_clock - it->second.made < METRO_PLACES_FIELD_TICKS)) {
		it->second.used = _places_clock;
		return &it->second;
	}
	if (_field_made || MetroPlainRoadBits(road) == ROAD_NONE) return nullptr;
	_field_made = true;
	RoadField &field = _road_fields[road.base()];
	field.made = field.used = _places_clock;
	field.distance.clear();
	static std::vector<TileIndex> queue;
	queue.assign(1, road);
	field.distance[road.base()] = 0;
	for (size_t i = 0; i < queue.size() && queue.size() < METRO_PLACES_FIELD_MAX_TILES; i++) {
		TileIndex tile = queue[i];
		uint8_t next = field.distance[tile.base()] + 1;
		if (next >= MetroRoadPath::MAX_LENGTH) break;
		for (DiagDirection dir : EnumRange(DiagDirection::End)) {
			if (!MetroCanFollowRoad(tile, dir)) continue;
			TileIndex n = TileAddByDiagDir(tile, dir);
			if (field.distance.emplace(n.base(), next).second) queue.push_back(n);
		}
	}
	return &field;
}

/**
 * Find the shortest way along the roads; of ways of the same length a random one.
 * @param from_is_popular The popular place, whose distances are kept, is the start, not the end.
 */
bool MetroFindRoadPath(TileIndex from, TileIndex to, bool from_is_popular, MetroRoadPath &path)
{
	path = {};
	const TileIndex popular = from_is_popular ? from : to;
	const RoadField *field = GetRoadField(popular);
	if (field == nullptr) return false;
	TileIndex tile = from_is_popular ? to : from;
	auto it = field->distance.find(tile.base());
	if (it == field->distance.end()) return false;
	std::array<DiagDirection, MetroRoadPath::MAX_LENGTH> dirs;
	uint n = 0;
	for (uint left = it->second; left > 0; left--) {
		DiagDirection best = DiagDirection::Invalid;
		uint count = 0;
		for (DiagDirection dir : EnumRange(DiagDirection::End)) {
			auto next = field->distance.find(TileAddByDiagDir(tile, dir).base());
			if (next == field->distance.end() || next->second != left - 1 || !MetroCanFollowRoad(tile, dir)) continue;
			/* Go straight on where possible, people do not zigzag. */
			if (n > 0 && dir == dirs[n - 1]) { best = dir; break; }
			if (InteractiveRandomRange(++count) == 0) best = dir;
		}
		if (best == DiagDirection::Invalid) return false; // The road has changed.
		dirs[n++] = best;
		tile = TileAddByDiagDir(tile, best);
	}
	if (from_is_popular) {
		for (uint i = n; i-- > 0;) path.Push(ReverseDiagDir(dirs[i]));
	} else {
		for (uint i = 0; i < n; i++) path.Push(dirs[i]);
	}
	return true;
}

/** Name of a place for the tooltip of a pedestrian. */
std::string MetroPlaceName(const MetroPlace &place)
{
	if (!IsValidTile(place.tile)) return {};
	switch (GetTileType(place.tile)) {
		case TileType::House: {
			std::string house = GetString(HouseSpec::Get(GetHouseType(place.tile))->building_name);
			std::string town = GetString(STR_TOWN_NAME, GetTownIndex(place.tile));
			return GetString(place.kind == MetroPlaceKind::Home ? STR_METRO_PERSON_HOME : STR_METRO_PERSON_BUILDING, house, town);
		}
		case TileType::Station: return GetString(STR_STATION_NAME, GetStationIndex(place.tile));
		case TileType::Object: return GetString(STR_METRO_PERSON_SIGHT);
		default: return {};
	}
}

/** Console: the most popular places of a town. */
void MetroPlacesConsoleList(const Town *t)
{
	const MetroTownPlaces *tp = MetroGetTownPlaces(t);
	if (tp == nullptr) return;
	IConsolePrint(CC_INFO, "{}: homes {} ({} people), popular places {} (weight {}), roads {}", GetString(STR_TOWN_NAME, t->index), tp->homes.places.size(), tp->homes.Total(), tp->spots.places.size(), tp->spots.Total(), tp->roads);
	std::vector<std::pair<uint, const MetroPlace *>> list;
	uint32_t last = 0;
	for (const MetroPlace &p : tp->spots.places) {
		list.emplace_back(p.upto - last, &p);
		last = p.upto;
	}
	std::ranges::sort(list, std::greater{}, [](const auto &e) { return e.first; });
	for (size_t i = 0; i < std::min<size_t>(list.size(), 8); i++) {
		IConsolePrint(CC_DEFAULT, "  {}% {} at ({}, {})", list[i].first * 100 / tp->spots.Total(), MetroPlaceName(*list[i].second), TileX(list[i].second->tile), TileY(list[i].second->tile));
	}
}
