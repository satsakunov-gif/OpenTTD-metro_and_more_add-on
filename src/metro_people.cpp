/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/**
 * @file metro_people.cpp Metro mod: the people of the towns on screen, on the streets and in the metro.
 *
 * Everybody has a place they come from and a place they go to, both chosen by popularity (metro_places.cpp): from a home to
 * a shop, office, sight, station or the stadium, or back. Short ways are walked. Where trains run, a part of the people
 * takes the metro: they walk to the entrance, come down the stairs to the platform, wait for a train that really calls at
 * their station, ride in it and walk from the entrance there to the place they wanted to reach.
 *
 * Visual and not saved, random numbers are the interactive ones. Only towns and stations in a close viewport are simulated.
 * A person moves by a pixel every #METRO_PEDESTRIANS_STEP_TICKS ticks, a quarter of the people in each tick.
 */

#include "stdafx.h"
#include "metro_people.h"
#include "metro_overlay.h"
#include "metro_places.h"
#include "metro_sprites.h"
#include "metro_stations.h"
#include "metro_underground.h"
#include "metro_walkers.h"
#include "cargotype.h"
#include "company_base.h"
#include "console_func.h"
#include "direction_func.h"
#include "gfx_func.h"
#include "landscape.h"
#include "order_base.h"
#include "road_map.h"
#include "settings_type.h"
#include "station_base.h"
#include "strings_func.h"
#include "tile_cmd.h"
#include "town.h"
#include "train.h"
#include "viewport_func.h"
#include "window_gui.h"
#include "zoom_func.h"
#include "core/random_func.hpp"
#include "3rdparty/robin_hood/robin_hood.h"
#include "table/metro_traffic_tables.h"
#include "table/sprites.h"
#include "table/strings.h"

#include <unordered_map>

#include "safeguards.h"

enum class PersonState : uint8_t {
	Leave,    ///< From the door to the sidewalk.
	Street,   ///< Along the road.
	Enter,    ///< From the sidewalk to the door.
	Inside,   ///< On the way between the entrance and the platform, not visible.
	Arrive,   ///< From the stairs to a place on the platform.
	Wait,
	Change,   ///< To the stairs, the train stops at another platform.
	Board,    ///< To the door of the train.
	Ride,
	Alight,   ///< Just out of the train, walks to the stairs.
	GiveUp,   ///< No train came: back to the stairs and home.
};

/** Next corner of the way; people walk along one axis at a time. */
struct PersonPoint { int x, y, z; };

struct MetroPerson {
	uint32_t id = 0;
	uint16_t town = 0;                 ///< Town on whose streets the way began.
	uint8_t colour = 0;
	PersonState state = PersonState::Leave;
	bool metro = false;
	uint8_t leg = 0;                   ///< Way along the streets: 0 from the start, 1 behind the metro.
	uint8_t path_pos = 0;
	uint8_t progress = 0;
	bool right = false;                ///< Sidewalk on the right.
	uint8_t point = 0;
	uint8_t point_count = 0;
	uint8_t hold = 0;                  ///< Steps to stand still (or to stay unseen) first.
	DiagDirection dir = DiagDirection::NE;
	uint8_t layer = 0;                 ///< Layer of the platform; 0: on the surface.
	uint8_t side = 0;                  ///< Platform behind (0) or in front of (1) the track.
	uint16_t steps = 0;                ///< In the present state.
	uint16_t segment = 0;              ///< Length of the piece of the way.
	int8_t from_z = 0;
	int x = 0, y = 0, z = 0;           ///< World pixels.
	TileIndex tile = INVALID_TILE;     ///< Tile with which it is drawn.
	uint32_t next_on_tile = UINT32_MAX;
	VehicleID train = VehicleID::Invalid();
	StationID station_from = StationID::Invalid();
	StationID station_to = StationID::Invalid();
	MetroPlace from, to;
	std::array<TileIndex, 2> start{INVALID_TILE, INVALID_TILE}; ///< Road tile where each way begins.
	std::array<MetroRoadPath, 2> path;
	std::array<MetroPlace, 2> door;    ///< The metro entrances: where the first way ends and the second begins.
	std::array<PersonPoint, 5> points{};
};

/** A metro station where trains of a player call. */
struct MetroStop {
	struct Connection {
		StationID station;
		std::vector<VehicleID> trains;
	};
	std::vector<MetroPlatform> platforms;
	std::vector<MetroPlace> entrances;
	std::vector<Connection> connections;
	MetroPlaceList homes;         ///< Around the entrances.
	MetroPlaceList spots;
	bool in_view = false;
	bool places_known = false;
	uint16_t town = UINT16_MAX;
	uint people = 0;              ///< People at the platforms.
};

static std::vector<MetroPerson> _people;
static std::unordered_map<uint16_t, MetroStop> _stops;                       ///< Stations of the metro by number.
static std::unordered_map<uint16_t, uint> _people_in_town;                   ///< On the streets, by town.
static robin_hood::unordered_flat_map<uint32_t, uint32_t> _people_on_tile;   ///< First person of each tile, see MetroPerson::next_on_tile.
static bool _people_index_valid = false;
static uint32_t _people_ticks = 0;
static bool _stops_valid = false;

static constexpr int PLATFORM_Z = 1;           ///< Height of the platforms.

void MetroPeopleReset()
{
	_people.clear();
	_stops.clear();
	_people_in_town.clear();
	_people_on_tile.clear();
	_people_index_valid = false;
	_people_ticks = 0;
	_stops_valid = false;
}

static bool PeopleEnabled() { return _settings_game.economy.metro_pedestrians; }

/* ---------------------------------------------------------------------------------------------- */
/* Stations                                                                                       */
/* ---------------------------------------------------------------------------------------------- */

static MetroStop *GetStop(StationID station)
{
	auto it = _stops.find(station.base());
	return it == _stops.end() ? nullptr : &it->second;
}

/** Look up the stations of the metro, their platforms and entrances, and which trains connect them. */
static void UpdateStops()
{
	std::unordered_map<uint16_t, MetroStop> old;
	old.swap(_stops);
	_stops_valid = true;
	if (_metro_overlay.empty()) return;
	for (TileIndex tile : MetroListPlayerEntrances()) {
		MetroPlace door;
		door.tile = tile;
		door.kind = MetroPlaceKind::Entrance;
		TileIndex platform = MetroPlatformOfEntrance(tile, GetMetroEntranceOwner(tile));
		if (platform == INVALID_TILE || !MetroPlaceAtRoad(door)) continue;
		_stops[MetroOverlayStationIndex(platform).base()].entrances.push_back(door);
	}
	for (auto &[id, stop] : _stops) {
		const Station *st = Station::Get(StationID(id));
		for (TileIndex tile : st->train_station) {
			MetroPlatform p;
			if (MetroOverlayStationIndex(tile) == st->index && MetroGetPlatformAt(tile, p) && p.start == tile) stop.platforms.push_back(p);
		}
		/* The places around stay until they are looked up again. */
		if (auto it = old.find(id); it != old.end()) {
			stop.homes = std::move(it->second.homes);
			stop.spots = std::move(it->second.spots);
			stop.in_view = it->second.in_view;
			stop.town = it->second.town;
		}
	}
	robin_hood::unordered_flat_set<const OrderList *> known;
	std::vector<StationID> calls;
	std::vector<VehicleID> trains;
	for (const Train *v : Train::IterateFrontOnly()) {
		if (!v->IsPrimaryVehicle() || v->orders == nullptr || !known.insert(v->orders).second) continue;
		calls.clear();
		for (const Order *o : v->Orders()) {
			if (!o->IsType(OT_GOTO_STATION)) continue;
			StationID s = o->GetDestination().ToStationID();
			if (_stops.contains(s.base()) && std::ranges::find(calls, s) == calls.end()) calls.push_back(s);
		}
		if (calls.size() < 2) continue;
		trains.clear();
		for (const Vehicle *u = v->FirstShared(); u != nullptr; u = u->NextShared()) {
			if (!u->vehstatus.Any({VehState::Stopped, VehState::Crashed})) trains.push_back(u->index);
		}
		if (trains.empty()) continue;
		for (StationID a : calls) {
			MetroStop &stop = _stops[a.base()];
			for (StationID b : calls) {
				if (a == b) continue;
				auto it = std::ranges::find(stop.connections, b, &MetroStop::Connection::station);
				if (it == stop.connections.end()) it = stop.connections.insert(it, {b, {}});
				it->trains.insert(it->trains.end(), trains.begin(), trains.end());
			}
		}
	}
}

/** The entrance of the station that is nearest to a tile. */
static const MetroPlace *NearestEntrance(const MetroStop &stop, TileIndex tile, uint &distance)
{
	const MetroPlace *best = nullptr;
	distance = UINT_MAX;
	for (const MetroPlace &e : stop.entrances) {
		uint d = DistanceManhattan(e.road, tile);
		if (d < distance) {
			distance = d;
			best = &e;
		}
	}
	return best;
}

/** Look up which places are within walking distance of one station (one per tick). */
static void UpdateStopPlaces()
{
	for (auto &[id, stop] : _stops) {
		if (stop.places_known || stop.entrances.empty() || stop.connections.empty()) continue;
		const Town *t = ClosestTownFromTile(stop.entrances.front().tile, UINT_MAX);
		if (t == nullptr) return;
		const MetroTownPlaces *tp = MetroGetTownPlaces(t);
		if (tp == nullptr) return;
		stop.places_known = true;
		stop.town = t->index.base();
		auto near = [&, &stop = stop](const MetroPlaceList &all, MetroPlaceList &list) {
			list.places.clear();
			uint32_t last = 0;
			for (const MetroPlace &p : all.places) {
				uint weight = p.upto - last;
				last = p.upto;
				uint distance;
				if (NearestEntrance(stop, p.road, distance) == nullptr || distance > METRO_PEOPLE_ENTRANCE_RADIUS) continue;
				list.Add(p, weight);
			}
		};
		near(tp->homes, stop.homes);
		near(tp->spots, stop.spots);
		return;
	}
}

/** The station another is reached from, chosen by how popular the places around it are. */
static const MetroStop::Connection *PickConnection(const MetroStop &stop, bool to_home)
{
	const MetroStop::Connection *best = nullptr;
	uint32_t sum = 0;
	for (const MetroStop::Connection &c : stop.connections) {
		const MetroStop *other = GetStop(c.station);
		if (other == nullptr) continue;
		uint32_t weight = (to_home ? other->homes : other->spots).Total();
		sum += weight;
		if (weight > 0 && InteractiveRandomRange(sum) < weight) best = &c;
	}
	return best;
}

/* ---------------------------------------------------------------------------------------------- */
/* Walking                                                                                        */
/* ---------------------------------------------------------------------------------------------- */

static bool IsVisibleState(const MetroPerson &p)
{
	return p.state != PersonState::Inside && p.state != PersonState::Ride && !(p.state == PersonState::Alight && p.hold > 0);
}

/** Whether the person is in the world that is shown now. */
static bool IsShown(const MetroPerson &p)
{
	if (!IsVisibleState(p)) return false;
	return p.layer == 0 ? !_metro_underground_view : _metro_underground_view && p.layer == _metro_underground_view_layer;
}

static void MarkPersonDirty(const MetroPerson &p)
{
	if (!IsShown(p)) return;
	Point pt = RemapCoords(p.x, p.y, p.z);
	MarkAllViewportsDirty(pt.x - 6 * ZOOM_BASE, pt.y - 14 * ZOOM_BASE, pt.x + 6 * ZOOM_BASE, pt.y + 4 * ZOOM_BASE);
}

static void PlacePerson(MetroPerson &p, int x, int y, int z)
{
	p.x = x;
	p.y = y;
	p.z = z;
}

static void SetTile(MetroPerson &p, TileIndex tile)
{
	if (p.tile == tile) return;
	p.tile = tile;
	_people_index_valid = false;
}

static void SetState(MetroPerson &p, PersonState state)
{
	p.state = state;
	p.steps = 0;
	p.point = p.point_count = 0;
	_people_index_valid = false;
}

/** The piece of the way to the next point begins. */
static void BeginSegment(MetroPerson &p)
{
	if (p.point >= p.point_count) return;
	const PersonPoint &g = p.points[p.point];
	p.segment = static_cast<uint16_t>(std::max(1, abs(g.x - p.x) + abs(g.y - p.y)));
	p.from_z = static_cast<int8_t>(p.layer == 0 ? 0 : p.z);
}

static void AddPoint(MetroPerson &p, int x, int y, int z)
{
	p.points[p.point_count++] = {x, y, z};
	if (p.point_count == 1) BeginSegment(p);
}

/** A step towards the next point; true at the end of the way. */
static bool StepToPoints(MetroPerson &p)
{
	while (p.point < p.point_count) {
		const PersonPoint &g = p.points[p.point];
		const int left = abs(g.x - p.x) + abs(g.y - p.y);
		if (left == 0) {
			p.point++;
			BeginSegment(p);
			continue;
		}
		if (g.x != p.x) {
			p.dir = g.x < p.x ? DiagDirection::NE : DiagDirection::SW;
			p.x += g.x < p.x ? -1 : 1;
		} else {
			p.dir = g.y < p.y ? DiagDirection::NW : DiagDirection::SE;
			p.y += g.y < p.y ? -1 : 1;
		}
		if (p.layer == 0) {
			p.z = GetSlopePixelZ(p.x, p.y);
		} else {
			p.z = g.z + (p.from_z - g.z) * (left - 1) / p.segment;
			SetTile(p, TileVirtXY(p.x, p.y));
		}
		return false;
	}
	return true;
}

/** The middle of the edge of a road tile where the door of a place is. */
static Point DoorPoint(TileIndex road, DiagDirection side)
{
	TileIndexDiffC d = TileIndexDiffCByDiagDir(side);
	/* Not over the edge: the building may stand on a slope. */
	return {static_cast<int>(TileX(road) * TILE_SIZE) + std::min<int>(8 + d.x * 8, 15), static_cast<int>(TileY(road) * TILE_SIZE) + std::min<int>(8 + d.y * 8, 15)};
}

static const MetroTileWay &PersonWay(const MetroPerson &p)
{
	const MetroRoadPath &path = p.path[p.leg];
	DiagDirection in = path.Get(p.path_pos == 0 ? 0 : p.path_pos - 1);
	DiagDirection out = path.Get(std::min<uint>(p.path_pos, path.Length() - 1));
	return MetroGetTileWay(in, out, p.right ? MetroLane::SidewalkRight : MetroLane::SidewalkLeft);
}

static void PlaceOnSidewalk(MetroPerson &p)
{
	const MetroTileWay::Step &step = PersonWay(p).steps[p.progress];
	int x = TileX(p.tile) * TILE_SIZE + step.x, y = TileY(p.tile) * TILE_SIZE + step.y;
	PlacePerson(p, x, y, GetSlopePixelZ(x, y));
	DiagDirection dir = DirToDiagDir(step.dir);
	if (IsDiagonalDirection(step.dir)) p.dir = dir;
}

/** Begin a way along the streets, at the door of @p place. */
static void BeginStreet(MetroPerson &p, const MetroPlace &place)
{
	SetState(p, PersonState::Leave);
	p.layer = 0;
	p.path_pos = 0;
	p.progress = TILE_SIZE / 2;
	SetTile(p, p.start[p.leg]);
	const MetroRoadPath &path = p.path[p.leg];
	p.right = InteractiveRandomRange(2) == 0;
	int x = TileX(p.tile) * TILE_SIZE + 8, y = TileY(p.tile) * TILE_SIZE + 8;
	if (path.Length() > 0) {
		TileIndexDiffC d = TileIndexDiffCByDiagDir(path.Get(0));
		if (place.side != DiagDirection::Invalid) {
			TileIndexDiffC s = TileIndexDiffCByDiagDir(place.side);
			int right = s.x * -d.y + s.y * d.x;
			if (right != 0) p.right = right > 0; // On the side of the road where the door is.
		}
		PlaceOnSidewalk(p);
		x = p.x;
		y = p.y;
	}
	if (place.side != DiagDirection::Invalid) {
		Point door = DoorPoint(p.tile, place.side);
		PlacePerson(p, door.x, door.y, GetSlopePixelZ(door.x, door.y));
	} else {
		PlacePerson(p, x, y, GetSlopePixelZ(x, y));
	}
	AddPoint(p, x, y, 0);
}

/** Along the sidewalk; true at the end of the way. */
static bool StepStreet(MetroPerson &p)
{
	const MetroRoadPath &path = p.path[p.leg];
	if (path.Length() == 0 || (p.path_pos >= path.Length() && p.progress >= TILE_SIZE / 2)) return true;
	p.progress++;
	if (p.progress >= PersonWay(p).length) {
		p.progress = 0;
		SetTile(p, TileAddByDiagDir(p.tile, path.Get(p.path_pos++)));
	}
	PlaceOnSidewalk(p);
	return false;
}

/* ---------------------------------------------------------------------------------------------- */
/* On the platform                                                                                */
/* ---------------------------------------------------------------------------------------------- */

/** World position on a platform: pixels along it and across the track. */
static PersonPoint PlatformPoint(const MetroPlatform &pf, int along, int across, int z = PLATFORM_Z)
{
	int x = TileX(pf.start) * TILE_SIZE, y = TileY(pf.start) * TILE_SIZE;
	return pf.axis == Axis::X ? PersonPoint{x + along, y + across, z} : PersonPoint{x + across, y + along, z};
}

static int AlongPlatform(const MetroPlatform &pf, int x, int y)
{
	return pf.axis == Axis::X ? x - static_cast<int>(TileX(pf.start) * TILE_SIZE) : y - static_cast<int>(TileY(pf.start) * TILE_SIZE);
}

/* Across the track, for the platform behind it and the one in front of it (see metro_platform() in metro_render_sprites.py). */
static constexpr std::array<int, 2> PLATFORM_STAIRS{2, 14};
static constexpr std::array<int, 2> PLATFORM_LANE{4, 12};
static constexpr std::array<int, 2> PLATFORM_EDGE{5, 11};
static constexpr int STAIRS_FOOT = 14;                    ///< Along the tile with the stairs.
static constexpr std::array<int, 2> STAIRS_END{6, 9};
static constexpr std::array<int, 2> STAIRS_END_Z{5, -2};  ///< Behind they lead up, in front down to a passage.

/** The tile with stairs nearest to a place on the platform. */
static int NearestStairs(const MetroPlatform &pf, int along)
{
	int best = 0, best_distance = INT_MAX;
	for (uint i = 0; i < pf.length; i++) {
		if (!pf.HasStairs(i)) continue;
		int d = abs(static_cast<int>(i * TILE_SIZE) + STAIRS_FOOT - along);
		if (d < best_distance) {
			best_distance = d;
			best = i;
		}
	}
	return best * TILE_SIZE;
}

/** Where to wait: along and across the platform. */
static PersonPoint WaitingPoint(const MetroPlatform &pf, uint side)
{
	int along = 2 + InteractiveRandomRange(pf.length * TILE_SIZE - 4);
	bool stairs = pf.HasStairs(along / TILE_SIZE);
	/* Beside the stairs there is only the way along the edge. */
	int across = side == 0 ? (stairs ? 4 : 3 + InteractiveRandomRange(2)) : (stairs ? 12 : 12 + InteractiveRandomRange(3));
	return PlatformPoint(pf, along, across);
}

/** Along the platform to a point: first to the lane, then along, then across. */
static void WalkOnPlatform(MetroPerson &p, const MetroPlatform &pf, const PersonPoint &to)
{
	PersonPoint a = PlatformPoint(pf, AlongPlatform(pf, p.x, p.y), PLATFORM_LANE[p.side]);
	PersonPoint b = PlatformPoint(pf, AlongPlatform(pf, to.x, to.y), PLATFORM_LANE[p.side]);
	AddPoint(p, a.x, a.y, a.z);
	AddPoint(p, b.x, b.y, b.z);
	AddPoint(p, to.x, to.y, to.z);
}

static void WalkToStairs(MetroPerson &p, const MetroPlatform &pf)
{
	int stairs = NearestStairs(pf, AlongPlatform(pf, p.x, p.y));
	WalkOnPlatform(p, pf, PlatformPoint(pf, stairs + STAIRS_FOOT, PLATFORM_STAIRS[p.side]));
	PersonPoint end = PlatformPoint(pf, stairs + STAIRS_END[p.side], PLATFORM_STAIRS[p.side], STAIRS_END_Z[p.side]);
	AddPoint(p, end.x, end.y, end.z);
}

/** Come down (or up) the stairs of a platform and walk to a place there; at once if @p there. */
static void ArriveOnPlatform(MetroPerson &p, const MetroPlatform &pf, uint side, bool there)
{
	SetState(p, PersonState::Arrive);
	p.layer = pf.layer;
	p.side = side;
	PersonPoint to = WaitingPoint(pf, side);
	if (there) {
		PlacePerson(p, to.x, to.y, to.z);
	} else {
		int stairs = NearestStairs(pf, InteractiveRandomRange(pf.length * TILE_SIZE));
		PersonPoint begin = PlatformPoint(pf, stairs + STAIRS_END[side], PLATFORM_STAIRS[side], STAIRS_END_Z[side]);
		PersonPoint foot = PlatformPoint(pf, stairs + STAIRS_FOOT, PLATFORM_STAIRS[side]);
		PlacePerson(p, begin.x, begin.y, begin.z);
		AddPoint(p, foot.x, foot.y, foot.z);
		/* The corners behind the foot of the stairs are worked out from there. */
		PersonPoint a = PlatformPoint(pf, stairs + STAIRS_FOOT, PLATFORM_LANE[side]);
		PersonPoint b = PlatformPoint(pf, AlongPlatform(pf, to.x, to.y), PLATFORM_LANE[side]);
		AddPoint(p, a.x, a.y, a.z);
		AddPoint(p, b.x, b.y, b.z);
		AddPoint(p, to.x, to.y, to.z);
	}
	SetTile(p, TileVirtXY(p.x, p.y));
}

/** Whether the train takes passengers at the station now. */
static bool IsTrainAt(const Vehicle *v, StationID station)
{
	return v != nullptr && v->type == VehicleType::Train && v->IsFrontEngine() && v->last_station_visited == station && v->current_order.IsAnyLoadingType();
}

static bool CallsAt(const Vehicle *v, StationID station)
{
	for (const Order *o : v->Orders()) {
		if (o->IsType(OT_GOTO_STATION) && o->GetDestination().ToStationID() == station) return true;
	}
	return false;
}

/** A random carriage of the train that stands at a platform of the station. */
static const Vehicle *PickCarriage(const Vehicle *v, StationID station, MetroPlatform &pf)
{
	const Vehicle *best = nullptr;
	uint count = 0;
	for (const Vehicle *u = v; u != nullptr; u = u->Next()) {
		if (u->vehstatus.Test(VehState::Hidden) || MetroOverlayStationIndex(u->tile) != station) continue;
		if (InteractiveRandomRange(++count) == 0) best = u;
	}
	return best != nullptr && MetroGetPlatformAt(best->tile, pf) ? best : nullptr;
}

static int DoorAlong(const MetroPlatform &pf, const Vehicle *carriage)
{
	return Clamp(AlongPlatform(pf, carriage->x_pos, carriage->y_pos) + static_cast<int>(InteractiveRandomRange(5)) - 2, 1, pf.length * static_cast<int>(TILE_SIZE) - 2);
}

/** Look for a train to the station the person wants to reach. */
static void LookForTrain(MetroPerson &p)
{
	const Station *st = Station::GetIfValid(p.station_from);
	if (st == nullptr) return;
	for (const Vehicle *v : st->loading_vehicles) {
		if (!IsTrainAt(v, p.station_from) || !CallsAt(v, p.station_to)) continue;
		MetroPlatform pf, own;
		const Vehicle *carriage = PickCarriage(v, p.station_from, pf);
		if (carriage == nullptr || !MetroGetPlatformAt(p.tile, own)) continue;
		if (pf.start == own.start) {
			SetState(p, PersonState::Board);
			p.hold = InteractiveRandomRange(8);
			p.train = v->index;
			WalkOnPlatform(p, own, PlatformPoint(own, DoorAlong(own, carriage), PLATFORM_EDGE[p.side]));
		} else {
			SetState(p, PersonState::Change);
			p.train = v->index;
			WalkToStairs(p, own);
		}
		return;
	}
}

static const MetroPlatform *RandomPlatform(const MetroStop &stop)
{
	return stop.platforms.empty() ? nullptr : &stop.platforms[InteractiveRandomRange(static_cast<uint32_t>(stop.platforms.size()))];
}

/* ---------------------------------------------------------------------------------------------- */
/* The way of a person                                                                            */
/* ---------------------------------------------------------------------------------------------- */

/** One step (a pixel); false when the person has arrived or cannot go on. */
static bool StepPerson(MetroPerson &p)
{
	p.steps++;
	if (p.hold > 0) {
		p.hold--;
		return true;
	}
	if (p.layer != 0 && p.state != PersonState::Inside && p.state != PersonState::Ride) {
		/* The platform may be gone. */
		StationID at = MetroOverlayStationIndex(p.tile);
		if (at == StationID::Invalid() || (at != p.station_from && at != p.station_to)) return false;
	}

	switch (p.state) {
		case PersonState::Leave:
			if (StepToPoints(p)) SetState(p, PersonState::Street);
			return true;

		case PersonState::Street: {
			if (MetroPlainRoadBits(p.tile) == ROAD_NONE) return false;
			if (!StepStreet(p)) return true;
			const MetroPlace &place = p.metro && p.leg == 0 ? p.door[0] : p.to;
			SetState(p, PersonState::Enter);
			if (place.side != DiagDirection::Invalid) {
				Point door = DoorPoint(p.tile, place.side);
				AddPoint(p, door.x, door.y, 0);
			}
			return true;
		}

		case PersonState::Enter:
			if (!StepToPoints(p)) return true;
			if (!p.metro || p.leg == 1) return false;
			SetState(p, PersonState::Inside);
			p.hold = 10 + InteractiveRandomRange(20);
			return true;

		case PersonState::Inside: {
			if (p.leg == 1) {
				BeginStreet(p, p.door[1]);
				return true;
			}
			const MetroStop *stop = GetStop(p.station_from);
			const MetroPlatform *pf = stop == nullptr ? nullptr : RandomPlatform(*stop);
			if (pf == nullptr) return false;
			ArriveOnPlatform(p, *pf, InteractiveRandomRange(2), false);
			return true;
		}

		case PersonState::Arrive:
			if (!StepToPoints(p)) return true;
			SetState(p, PersonState::Wait);
			return true;

		case PersonState::Wait: {
			if (p.point < p.point_count) {
				StepToPoints(p); // Walks up and down.
				return true;
			}
			MetroPlatform pf;
			if (p.steps % METRO_PEOPLE_TRAIN_SCAN_TICKS != 0 || !MetroGetPlatformAt(p.tile, pf)) return true;
			/* Stands facing the track. */
			p.dir = pf.axis == Axis::X ? (p.side == 0 ? DiagDirection::SE : DiagDirection::NW) : (p.side == 0 ? DiagDirection::SW : DiagDirection::NE);
			p.point = p.point_count = 0;
			if (p.steps > METRO_PEOPLE_MAX_WAIT_STEPS) {
				SetState(p, PersonState::GiveUp);
				WalkToStairs(p, pf);
				return true;
			}
			LookForTrain(p);
			if (p.state == PersonState::Wait && InteractiveRandomRange(METRO_PEOPLE_STROLL_ONE_IN) == 0) WalkOnPlatform(p, pf, WaitingPoint(pf, p.side));
			return true;
		}

		case PersonState::Change: {
			if (!StepToPoints(p)) return true;
			const Vehicle *v = Vehicle::GetIfValid(p.train);
			MetroPlatform pf;
			if (IsTrainAt(v, p.station_from) && PickCarriage(v, p.station_from, pf) != nullptr) {
				ArriveOnPlatform(p, pf, InteractiveRandomRange(2), false);
				return true;
			}
			/* It is gone, but the next one will stop there, too. */
			const MetroStop *stop = GetStop(p.station_from);
			const MetroPlatform *other = stop == nullptr ? nullptr : RandomPlatform(*stop);
			if (other == nullptr) return false;
			ArriveOnPlatform(p, *other, InteractiveRandomRange(2), false);
			return true;
		}

		case PersonState::Board:
			if (!StepToPoints(p)) return true;
			if (IsTrainAt(Vehicle::GetIfValid(p.train), p.station_from)) {
				SetState(p, PersonState::Ride);
			} else {
				/* Missed it. */
				SetState(p, PersonState::Wait);
			}
			return true;

		case PersonState::Ride: {
			if (p.steps > METRO_PEOPLE_MAX_RIDE_STEPS) return false;
			if (p.steps % METRO_PEOPLE_TRAIN_SCAN_TICKS != 0) return true;
			const Vehicle *v = Vehicle::GetIfValid(p.train);
			if (v == nullptr || v->type != VehicleType::Train) return false;
			if (!IsTrainAt(v, p.station_to)) return true;
			MetroPlatform pf;
			const Vehicle *carriage = PickCarriage(v, p.station_to, pf);
			if (carriage == nullptr) return true;
			SetState(p, PersonState::Alight);
			p.layer = pf.layer;
			p.side = InteractiveRandomRange(2);
			p.hold = InteractiveRandomRange(16);
			PersonPoint at = PlatformPoint(pf, DoorAlong(pf, carriage), PLATFORM_EDGE[p.side]);
			PlacePerson(p, at.x, at.y, at.z);
			SetTile(p, TileVirtXY(p.x, p.y));
			WalkToStairs(p, pf);
			return true;
		}

		case PersonState::Alight:
			if (!StepToPoints(p)) return true;
			SetState(p, PersonState::Inside);
			p.leg = 1;
			p.hold = 10 + InteractiveRandomRange(20);
			return true;

		case PersonState::GiveUp:
			if (!StepToPoints(p)) return true;
			/* Home again by the same way. */
			p.path[1] = p.path[0].Reversed();
			p.start[1] = p.door[0].road;
			p.door[1] = p.door[0];
			p.to = p.from;
			SetState(p, PersonState::Inside);
			p.leg = 1;
			p.hold = 20;
			return true;
	}
	return false;
}

/* ---------------------------------------------------------------------------------------------- */
/* New people                                                                                     */
/* ---------------------------------------------------------------------------------------------- */

static void AddPerson(MetroPerson &p, uint16_t town)
{
	p.id = MetroNextActorID();
	p.town = town;
	p.colour = static_cast<uint8_t>(InteractiveRandomRange(METRO_CAR_COLOUR_COUNT));
	_people.push_back(p);
	_people_index_valid = false;
}

/** Somebody who walks all the way. */
static bool SpawnWalker(const Town *t)
{
	const MetroTownPlaces *tp = MetroGetTownPlaces(t);
	if (tp == nullptr) return false;
	const MetroPlace *home = tp->homes.Pick();
	if (home == nullptr) return false;
	const MetroPlace *spot = tp->spots.PickNear(home->road);
	if (spot == nullptr) return false;
	const bool from_home = InteractiveRandomRange(2) == 0;
	MetroPerson p;
	p.from = from_home ? *home : *spot;
	p.to = from_home ? *spot : *home;
	if (!MetroFindRoadPath(p.from.road, p.to.road, !from_home, p.path[0]) || p.path[0].Length() == 0) return false;
	p.start[0] = p.from.road;
	BeginStreet(p, p.from);
	AddPerson(p, t->index.base());
	return true;
}

/** Somebody who takes the metro at one station and gets off at another: places at both ends and the ways to the entrances. */
static bool MakePassenger(MetroPerson &p, StationID a, StationID b, bool to_home)
{
	const MetroStop *from = GetStop(a), *to = GetStop(b);
	if (from == nullptr || to == nullptr || from->platforms.empty() || to->platforms.empty()) return false;
	const MetroPlace *begin = (to_home ? from->spots : from->homes).Pick();
	const MetroPlace *end = (to_home ? to->homes : to->spots).Pick();
	if (begin == nullptr || end == nullptr) return false;
	uint distance;
	p.metro = true;
	p.from = *begin;
	p.to = *end;
	p.station_from = a;
	p.station_to = b;
	p.door[0] = *NearestEntrance(*from, begin->road, distance);
	p.door[1] = *NearestEntrance(*to, end->road, distance);
	p.start[0] = p.from.road;
	p.start[1] = p.door[1].road;
	return MetroFindRoadPath(p.from.road, p.door[0].road, false, p.path[0]) && MetroFindRoadPath(p.door[1].road, p.to.road, true, p.path[1]);
}

/** People on the platforms of a station: more when more passengers wait. */
static uint GetStopPeopleWanted(StationID station, const MetroStop &stop)
{
	const Station *st = Station::GetIfValid(station);
	if (st == nullptr || stop.connections.empty()) return 0;
	uint waiting = 0;
	for (const CargoSpec *cs : CargoSpec::Iterate()) {
		if (cs->classes.Test(CargoClass::Passengers)) waiting += st->goods[cs->Index()].CargoTotalCount();
	}
	uint tiles = 0;
	for (const MetroPlatform &pf : stop.platforms) tiles += pf.length;
	return std::min(std::max(waiting / METRO_PEOPLE_WAITING_PER_PERSON, METRO_PEOPLE_MIN_AT_STATION), tiles * METRO_PEOPLE_MAX_PER_PLATFORM_TILE);
}

/** A passenger from or to a station of the town. */
static bool SpawnPassenger(const Town *t)
{
	/* The more popular the places around a station, the more people use it. */
	StationID station = StationID::Invalid();
	uint32_t sum = 0;
	for (const auto &[id, stop] : _stops) {
		if (stop.town != t->index.base() || stop.connections.empty()) continue;
		uint32_t weight = stop.homes.Total() + stop.spots.Total();
		if (stop.people >= GetStopPeopleWanted(StationID(id), stop) * 2) continue; // Crowded, no train comes.
		sum += weight;
		if (weight > 0 && InteractiveRandomRange(sum) < weight) station = StationID(id);
	}
	if (station == StationID::Invalid()) return false;
	const bool to_home = InteractiveRandomRange(2) == 0;
	const bool arrives = InteractiveRandomRange(2) == 0;
	/* Looking from this station: an arrival comes from the places the others go to. */
	const MetroStop::Connection *c = PickConnection(*GetStop(station), arrives ? !to_home : to_home);
	if (c == nullptr) return false;
	MetroPerson p;
	if (!arrives) {
		if (!MakePassenger(p, station, c->station, to_home)) return false;
		BeginStreet(p, p.from);
	} else {
		if (!MakePassenger(p, c->station, station, to_home)) return false;
		p.state = PersonState::Ride;
		p.train = c->trains[InteractiveRandomRange(static_cast<uint32_t>(c->trains.size()))];
		if (IsTrainAt(Vehicle::GetIfValid(p.train), station)) return false; // Next time.
	}
	AddPerson(p, t->index.base());
	return true;
}

/** Somebody who is already at the platforms of a station on screen. */
static bool SpawnAtStop(StationID station, MetroStop &stop, bool there)
{
	const bool to_home = InteractiveRandomRange(2) == 0;
	const MetroStop::Connection *c = PickConnection(stop, to_home);
	const MetroPlatform *pf = RandomPlatform(stop);
	MetroPerson p;
	if (c == nullptr || pf == nullptr || !MakePassenger(p, station, c->station, to_home)) return false;
	ArriveOnPlatform(p, *pf, InteractiveRandomRange(2), there);
	AddPerson(p, stop.town);
	stop.people++;
	return true;
}

/** People of the town on its streets. */
uint MetroPeopleWanted(const Town *t)
{
	uint32_t flow = 0; // Passengers picked up last month.
	for (CargoType cargo : CargoSpec::town_production_cargo_mask[TownProductionEffect::Passengers]) {
		auto it = t->GetCargoSupplied(cargo);
		if (it != std::end(t->supplied)) flow += it->history[LAST_MONTH].transported;
	}
	uint count = t->cache.population / METRO_PEDESTRIANS_POPULATION_PER_PERSON + flow / METRO_PEDESTRIANS_FLOW_PER_PERSON;
	return std::min<uint>(count, METRO_PEDESTRIANS_MAX_PER_TOWN) + MetroTownMatchCrowd(t);
}

/* ---------------------------------------------------------------------------------------------- */
/* Ticks and drawing                                                                              */
/* ---------------------------------------------------------------------------------------------- */

/** Which stations are on screen, and who has left it. */
void MetroPeopleUpdateView()
{
	for (auto &[id, stop] : _stops) stop.in_view = false;
	if (!PeopleEnabled()) return;
	if (_metro_underground_view) {
		for (const Window *w : Window::IterateFromBack()) {
			const Viewport *vp = w->viewport;
			if (vp == nullptr || vp->zoom > ZoomLevel::Normal) continue;
			for (auto &[id, stop] : _stops) {
				for (const MetroPlatform &pf : stop.platforms) {
					Point pt = RemapCoords(TileX(pf.start) * TILE_SIZE, TileY(pf.start) * TILE_SIZE, 0);
					const int margin = (pf.length + 4) * TILE_PIXELS * ZOOM_BASE;
					if (pt.x + margin >= vp->virtual_left && pt.x - margin <= vp->virtual_left + vp->virtual_width &&
							pt.y + margin >= vp->virtual_top && pt.y - margin <= vp->virtual_top + vp->virtual_height) stop.in_view = true;
				}
			}
		}
	}
	auto town_in_view = [](uint16_t town) {
		auto it = MetroTownsInView().find(town);
		return it != MetroTownsInView().end() && it->second;
	};
	size_t gone = std::erase_if(_people, [&](const MetroPerson &p) {
		if (town_in_view(p.town)) return false;
		if (!p.metro) return true;
		const MetroStop *a = GetStop(p.station_from), *b = GetStop(p.station_to);
		return (a == nullptr || (!a->in_view && !town_in_view(a->town))) && (b == nullptr || (!b->in_view && !town_in_view(b->town)));
	});
	if (gone > 0) _people_index_valid = false;
}

static bool IsAtPlatform(const MetroPerson &p)
{
	return p.state == PersonState::Arrive || p.state == PersonState::Wait || p.state == PersonState::Change || p.state == PersonState::Board;
}

/** New people for the towns and stations on screen. */
static void SpawnPeople()
{
	_people_in_town.clear();
	for (auto &[id, stop] : _stops) stop.people = 0;
	for (const MetroPerson &p : _people) {
		if (p.layer == 0 && p.state != PersonState::Ride) _people_in_town[p.town]++;
		if (IsAtPlatform(p)) {
			if (MetroStop *stop = GetStop(p.station_from); stop != nullptr) stop->people++;
		}
	}
	for (const auto &[town, close] : MetroTownsInView()) {
		const Town *t = close ? Town::GetIfValid(town) : nullptr;
		if (t == nullptr || _people.size() >= METRO_PEOPLE_MAX_TOTAL || _people_in_town[town] >= MetroPeopleWanted(t)) continue;
		if (InteractiveRandomRange(100) >= METRO_PEOPLE_METRO_PERCENT || !SpawnPassenger(t)) SpawnWalker(t);
	}
	for (auto &[id, stop] : _stops) {
		if (!stop.in_view || _people.size() >= METRO_PEOPLE_MAX_TOTAL) continue;
		uint wanted = GetStopPeopleWanted(StationID(id), stop);
		/* An empty platform that has just come into view is filled at once. */
		if (stop.people < wanted) SpawnAtStop(StationID(id), stop, stop.people < wanted / 2);
	}
}

void MetroPeopleTick()
{
	if (!PeopleEnabled()) {
		for (const MetroPerson &p : _people) MarkPersonDirty(p);
		if (!_people.empty() || !_stops.empty()) MetroPeopleReset();
		return;
	}
	bool watched = _metro_underground_view || std::ranges::any_of(MetroTownsInView(), [](const auto &t) { return t.second; });
	if (!watched && _people.empty()) return;
	const uint32_t tick = _people_ticks++;
	if (!_stops_valid || tick % METRO_PEOPLE_LINES_TICKS == 0) UpdateStops();
	UpdateStopPlaces();

	bool removed = false;
	for (MetroPerson &p : _people) {
		if ((p.id + tick) % METRO_PEDESTRIANS_STEP_TICKS != 0) continue;
		const int x = p.x, y = p.y;
		const PersonState state = p.state;
		const uint8_t point = p.point;
		const bool still = p.state == PersonState::Ride || p.state == PersonState::Inside || (p.state == PersonState::Wait && point >= p.point_count);
		if (!still) MarkPersonDirty(p);
		if (!StepPerson(p)) {
			p.id = 0;
			removed = true;
			continue;
		}
		if (!still || p.state != state || p.x != x || p.y != y) MarkPersonDirty(p);
	}
	if (removed) {
		std::erase_if(_people, [](const MetroPerson &p) { return p.id == 0; });
		_people_index_valid = false;
	}
	if (tick % METRO_PEDESTRIANS_STEP_TICKS == 0) SpawnPeople();
}

/** Lists of the people on each tile, made when somebody has changed the tile and it is drawn. */
static void UpdatePeopleIndex()
{
	if (_people_index_valid) return;
	_people_index_valid = true;
	_people_on_tile.clear();
	for (uint32_t i = 0; i < _people.size(); i++) {
		MetroPerson &p = _people[i];
		if (!IsVisibleState(p) || p.tile == INVALID_TILE) continue;
		auto [it, first] = _people_on_tile.emplace(p.tile.base(), i);
		p.next_on_tile = first ? UINT32_MAX : it->second;
		it->second = i;
	}
}

/** Draw the people on a tile; only at a close zoom. */
void MetroPeopleDrawTile(const TileInfo *ti)
{
	if (_people.empty() || _cur_dpi == nullptr || _cur_dpi->zoom > ZoomLevel::Normal) return;
	UpdatePeopleIndex();
	auto it = _people_on_tile.find(ti->tile.base());
	if (it == _people_on_tile.end()) return;
	for (uint32_t i = it->second; i != UINT32_MAX; i = _people[i].next_on_tile) {
		const MetroPerson &p = _people[i];
		if (!IsShown(p)) continue;
		const bool stands = p.state == PersonState::Wait && p.point >= p.point_count;
		uint frame = stands ? 0 : ((p.x + p.y) / 2) % 4;
		uint image = to_underlying(p.dir) * 4 + frame; // 4 directions (NE, SE, SW, NW) x 4 frames of the step.
		/* On a platform the box lies above that of the floor. */
		const SpriteBounds bounds = p.layer == 0 ? SpriteBounds({0, 0, 0}, {1, 1, 8}, {}) : SpriteBounds({0, 0, 2}, {1, 1, 6}, {0, 0, -2});
		if (MetroHasSprite(MetroSpriteId::Pedestrian)) {
			/* Own walker from PNG files (stage 10). */
			AddSortableSpriteToDraw(MetroSprite(MetroSpriteId::Pedestrian, SPR_BLOT, image), PAL_NONE, p.x, p.y, p.z, bounds);
		} else if (MetroWalkerChoice look = MetroWalkerChoose(p.tile, p.id, p.colour, p.layer != 0); MetroWalkerSprite(look.index) != 0) {
			/* Drawn by code (stage 10): clothes by era, winter and umbrellas. */
			AddSortableSpriteToDraw(MetroWalkerSprite(look.index + image), look.pal, p.x, p.y, p.z, bounds);
		} else {
			AddSortableSpriteToDraw(SPR_BLOT, GetColourPalette(static_cast<Colours>(p.colour)), p.x, p.y, p.z + 2, SpriteBounds({0, 0, 0}, {1, 1, 4}, {}));
		}
	}
}

/* ---------------------------------------------------------------------------------------------- */
/* Cinema camera, tooltip, console                                                                */
/* ---------------------------------------------------------------------------------------------- */

static MetroTrafficActor MakeActor(const MetroPerson &p)
{
	return {p.id, true, p.x, p.y, p.dir, false, p.town};
}

/** Add the people on the streets. */
void MetroPeopleListActors(std::vector<MetroTrafficActor> &list)
{
	for (const MetroPerson &p : _people) {
		if (p.layer == 0 && IsVisibleState(p)) list.push_back(MakeActor(p));
	}
}

bool MetroPeopleFindActor(uint32_t id, MetroTrafficActor &actor)
{
	auto it = std::ranges::find(_people, id, &MetroPerson::id);
	if (it == _people.end() || it->layer != 0 || !IsVisibleState(*it)) return false;
	actor = MakeActor(*it);
	return true;
}

static std::string DescribePerson(const MetroPerson &p)
{
	const std::string from = MetroPlaceName(p.from), to = MetroPlaceName(p.to);
	if (!p.metro) return GetString(STR_METRO_PERSON_TOOLTIP, from, to);
	return GetString(STR_METRO_PERSON_TOOLTIP_METRO, from, to, GetString(STR_STATION_NAME, p.station_from), GetString(STR_STATION_NAME, p.station_to));
}

/** Tooltip of the person under the cursor: where from and where to. */
bool MetroPeopleShowTooltip(Window *w, TileIndex tile)
{
	if (_people.empty() || w->viewport == nullptr || w->viewport->zoom > ZoomLevel::Normal || !IsValidTile(tile)) return false;
	const Viewport *vp = w->viewport;
	const int x = ScaleByZoom(_cursor.pos.x - vp->left, vp->zoom) + vp->virtual_left;
	const int y = ScaleByZoom(_cursor.pos.y - vp->top, vp->zoom) + vp->virtual_top;
	const MetroPerson *best = nullptr;
	int best_distance = 6 * ZOOM_BASE;
	for (const MetroPerson &p : _people) {
		if (!IsShown(p)) continue;
		Point pt = RemapCoords(p.x, p.y, p.z + 4);
		int d = std::max(abs(pt.x - x), abs(pt.y - y));
		if (d < best_distance) {
			best_distance = d;
			best = &p;
		}
	}
	if (best == nullptr) return false;
	GuiShowTooltips(w, GetEncodedRawString(DescribePerson(*best)), TooltipCloseCondition::Hover);
	return true;
}

static constexpr std::array<std::string_view, 11> _person_state_names{"leaving", "street", "entering", "inside", "to the platform", "waiting", "changing", "boarding", "riding", "alighting", "giving up"};

void MetroPeopleConsoleStatus()
{
	std::array<uint, _person_state_names.size()> states{};
	for (const MetroPerson &p : _people) states[to_underlying(p.state)]++;
	std::string text;
	for (size_t i = 0; i < states.size(); i++) {
		if (states[i] != 0) text += fmt::format(" {} {},", _person_state_names[i], states[i]);
	}
	IConsolePrint(CC_INFO, "people {} (setting {}):{} metro stations {}", _people.size(), PeopleEnabled() ? "on" : "off", text, _stops.size());
	for (const auto &[id, stop] : _stops) {
		IConsolePrint(CC_DEFAULT, "  station {} '{}': {} platforms, {} entrances, {} connections, homes {} spots {}, people {} of {}{}", id, GetString(STR_STATION_NAME, StationID(id)), stop.platforms.size(),
				stop.entrances.size(), stop.connections.size(), stop.homes.Total(), stop.spots.Total(), stop.people, GetStopPeopleWanted(StationID(id), stop), stop.in_view ? ", on screen" : "");
	}
	for (size_t i = 0; i < std::min<size_t>(_people.size(), 6); i++) {
		std::string line = DescribePerson(_people[i]);
		std::ranges::replace(line, '\n', ';');
		IConsolePrint(CC_DEFAULT, "  {}: {}", _person_state_names[to_underlying(_people[i].state)], StrMakeValid(line));
	}
}

/** For tests: let the people walk for a while (the trains stand still) and check that nobody jumps. */
void MetroPeopleConsoleTest()
{
	std::unordered_map<uint32_t, std::tuple<int, int, PersonState>> last;
	uint jumps = 0, seen = 0, entered = 0, arrived = 0;
	for (uint tick = 0; tick < 6000; tick++) {
		MetroPlacesTick();
		std::unordered_map<uint32_t, PersonState> before;
		MetroPeopleTick();
		for (const MetroPerson &p : _people) {
			auto [it, is_new] = last.try_emplace(p.id, p.x, p.y, p.state);
			if (is_new) {
				seen++;
				continue;
			}
			auto &[x, y, state] = it->second;
			if (IsVisibleState(p) && state == p.state && abs(p.x - x) + abs(p.y - y) > 4) jumps++;
			if (state != p.state && p.state == PersonState::Inside && p.leg == 0) entered++;
			if (state != p.state && p.state == PersonState::Enter && (p.leg == 1 || !p.metro)) arrived++;
			it->second = {p.x, p.y, p.state};
		}
	}
	IConsolePrint(CC_INFO, "people: {} seen, {} went into the metro, {} reached their place, jumps {}", seen, entered, arrived, jumps);
}
