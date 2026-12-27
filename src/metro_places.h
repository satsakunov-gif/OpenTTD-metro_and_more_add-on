/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file metro_places.h Metro mod: where the people and cars of a town go: homes, popular places, ways along the roads (visual, not saved). */

#ifndef METRO_PLACES_H
#define METRO_PLACES_H

#include "direction_type.h"
#include "gfx_type.h"
#include "road_type.h"
#include "tile_type.h"
#include "town_type.h"

#include <array>
#include <string>
#include <vector>

/** The way through a tile for a lane on one side: where the car is at each pixel and which quarters it passes. */
struct MetroTileWay {
	uint8_t length = 0;
	uint8_t cell_count = 0;
	std::array<uint8_t, 3> cell_start{}; ///< Progress at which each quarter begins.
	std::array<uint8_t, 3> cell_part{};  ///< The quarters: bit 0 for x >= 8, bit 1 for y >= 8.
	struct Step { int8_t x, y; Direction dir; };
	std::array<Step, 28> steps{};
};

/** Where on the road: the lanes of the cars and the sidewalks, seen in the direction of travel. */
enum class MetroLane : uint8_t { CarLeft, CarRight, SidewalkLeft, SidewalkRight };

const MetroTileWay &MetroGetTileWay(DiagDirection in, DiagDirection out, MetroLane lane);

/** A way along the roads: the directions from tile to tile, two bits each. */
class MetroRoadPath {
	std::array<uint64_t, 2> bits{};
	uint8_t length = 0;
public:
	static constexpr uint MAX_LENGTH = 64;
	inline uint Length() const { return this->length; }
	inline DiagDirection Get(uint i) const { return static_cast<DiagDirection>((this->bits[i / 32] >> (i % 32 * 2)) & 3); }
	inline void Push(DiagDirection dir) { this->bits[this->length / 32] |= static_cast<uint64_t>(dir) << (this->length % 32 * 2); this->length++; }
	inline MetroRoadPath Reversed() const
	{
		MetroRoadPath r;
		for (uint i = this->length; i-- > 0;) r.Push(static_cast<DiagDirection>(to_underlying(this->Get(i)) ^ 2));
		return r;
	}
};

enum class MetroPlaceKind : uint8_t {
	Home,     ///< A house where people live.
	Business, ///< Shops and offices: houses that accept goods.
	Sight,    ///< Church, park, statue, landmark.
	Stadium,
	Station,  ///< A stop or station of the player on the surface.
	Entrance, ///< Way into the metro.
};

/** A place somebody comes from or goes to. */
struct MetroPlace {
	TileIndex tile = INVALID_TILE;                ///< The building.
	TileIndex road = INVALID_TILE;                ///< Road tile at its door.
	DiagDirection side = DiagDirection::Invalid;  ///< Side of the road tile where the door is; invalid: on the road tile itself.
	MetroPlaceKind kind = MetroPlaceKind::Home;
	uint32_t upto = 0;                            ///< Sum of the weights up to and with this place, see #MetroPlaceList.
};

/** Places with weights: the heavier one, the more often it is chosen. */
struct MetroPlaceList {
	std::vector<MetroPlace> places;
	inline uint32_t Total() const { return this->places.empty() ? 0 : this->places.back().upto; }
	void Add(MetroPlace place, uint weight);
	const MetroPlace *Pick() const;
	const MetroPlace *PickNear(TileIndex from) const;
};

/** What a town offers. */
struct MetroTownPlaces {
	MetroPlaceList homes; ///< Weight: residents.
	MetroPlaceList spots; ///< Weight: popularity.
	uint roads = 0;       ///< Road tiles of the town.
	uint32_t made = 0;    ///< When the list was made, see #MetroPlacesTick.
};

RoadBits MetroPlainRoadBits(TileIndex tile);
bool MetroCanFollowRoad(TileIndex tile, DiagDirection dir);
uint MetroTownRadius(const Town *t);
bool MetroPlaceAtRoad(MetroPlace &place);
const MetroTownPlaces *MetroGetTownPlaces(const Town *t);
bool MetroFindRoadPath(TileIndex from, TileIndex to, bool from_is_popular, MetroRoadPath &path);
std::string MetroPlaceName(const MetroPlace &place);
void MetroPlacesTick();
void MetroPlacesReset();
void MetroPlacesConsoleList(const Town *t);

#endif /* METRO_PLACES_H */
