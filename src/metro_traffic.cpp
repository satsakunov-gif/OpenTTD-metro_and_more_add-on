/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/**
 * @file metro_traffic.cpp Metro mod: private cars and traffic jams in active towns; the people are in metro_people.cpp.
 *
 * Everything here is visual and not saved. Cars are simulated only for active towns shown in a viewport (plus a margin),
 * and only while the settings allow them. A car drives from a home to a popular place or back, along a way worked out when
 * it starts (metro_places.cpp).
 *
 * Cars never touch each other: every quarter of a road tile (8 x 8 pixels, #_car_cells) belongs to one car. A car stops in
 * the middle of its quarter until the next one is free, and takes all quarters of a junction together with the first one
 * behind it, so nobody stands in a junction and cars there do not wait for each other. The quarters change hands only when
 * a car goes on to the next one, so a tick is little more than an addition per car.
 *
 * Jams slow the player's road vehicles on the roads of active towns: in the detailed area by the cars on the tile,
 * everywhere else by an estimate of the town (cars per road tile, busier in the centre). Without cars there are no jams.
 * Random numbers are the interactive ones, so the game random stays untouched.
 */

#include "stdafx.h"
#include "metro_traffic.h"
#include "metro_city.h"
#include "metro_people.h"
#include "metro_places.h"
#include "company_base.h"
#include "console_func.h"
#include "console_type.h"
#include "date_func.h"
#include "direction_func.h"
#include "gfx_func.h"
#include "landscape.h"
#include "network/network.h"
#include "road_map.h"
#include "road_func.h"
#include "roadveh.h"
#include "settings_type.h"
#include "sprite.h"
#include "cargotype.h"
#include "engine_base.h"
#include "tile_cmd.h"
#include "town.h"
#include "town_map.h"
#include "metro_underground.h"
#include "viewport_func.h"
#include "window_gui.h"
#include "zoom_func.h"
#include "core/random_func.hpp"
#include "timer/timer.h"
#include "timer/timer_game_tick.h"
#include "3rdparty/robin_hood/robin_hood.h"
#include "table/metro_traffic_tables.h"

#include <chrono>
#include <map>
#include <unordered_map>

#include "metro_sprites.h"

#include "safeguards.h"

static constexpr uint METRO_CAR_CELLS = 12; ///< Most quarters a car holds: one behind, its own, two junctions and one more.

/** A private car on its way; @p progress in pixels along its way through @p tile. */
struct MetroCar {
	uint32_t id = 0;                ///< Stable number for the cinema camera; 0: the slot is free.
	TileIndex tile = INVALID_TILE;
	DiagDirection in = DiagDirection::NE;  ///< Direction in which it came to the tile.
	DiagDirection out = DiagDirection::NE; ///< Direction in which it leaves it.
	uint8_t progress = 0;
	uint8_t path_pos = 0;           ///< Index in #path of the direction #out.
	uint8_t sprite = 0;             ///< Index in #_metro_car_sprites.
	uint8_t colour = 0;
	uint16_t town = 0;
	uint16_t waited = 0;            ///< Ticks without moving.
	uint16_t sub_progress = 0;      ///< Speed accumulated towards the next pixel.
	uint32_t speed = 0;             ///< Speed now, in 1/256 of the road vehicle speed units.
	MetroRoadPath path;
	/* Quarters: cells[0 .. held) belong to the car, it stands in cells[at]. */
	std::array<uint32_t, METRO_CAR_CELLS> cells{};
	uint8_t held = 0;
	uint8_t at = 0;
	uint8_t next_path_pos = 0;      ///< The next quarter to take: which tile of the way ...
	uint8_t next_cell = 0;          ///< ... and which quarter of the way through it.
	TileIndex next_tile = INVALID_TILE;
	Point pos{};                    ///< World pixel.
	int z = 0;
	Direction image = Direction::N;
	uint8_t aside = 0;              ///< Pixels it has pulled over to the kerb for a road vehicle of a player.
};

static std::vector<MetroCar> _cars;             ///< Slots; an index stays valid while the car lives.
static std::vector<uint32_t> _free_car_slots;
static uint _car_count = 0;
static robin_hood::unordered_flat_map<uint32_t, uint32_t> _car_cells;    ///< Quarter (tile * 4 + part) -> index in #_cars.
static std::unordered_map<uint16_t, bool> _towns_in_view;                ///< Active towns simulated in detail (value: pedestrians too).
std::map<uint16_t, uint8_t> _town_jam_estimate;                          ///< Slowdown in percent at the centre of each active town (saved in the MTCT chunk).
static uint32_t _next_actor_id = 0;                                      ///< Numbers of the cars and pedestrians.

static int32_t _car_speed_month = -1;                   ///< Month of #_car_speed.
static uint _car_speed = METRO_CARS_FALLBACK_SPEED;      ///< Top speed of the cars.

uint32_t MetroNextActorID() { return ++_next_actor_id; }

void MetroTrafficReset()
{
	_cars.clear();
	_free_car_slots.clear();
	_car_count = 0;
	_car_cells.clear();
	_towns_in_view.clear();
	_town_jam_estimate.clear();
	_car_speed_month = -1;
	MetroPeopleReset();
	MetroPlacesReset();
}

static bool CarsEnabled() { return _settings_game.economy.metro_town_cars; }

/** The way of the cars through a tile, for the side of the road on which the game drives. */
static inline const MetroTileWay &CarWay(DiagDirection in, DiagDirection out)
{
	return MetroGetTileWay(in, out, _settings_game.vehicle.road_side == RoadVehicleDrivingSide::Right ? MetroLane::CarRight : MetroLane::CarLeft);
}

static bool IsJunction(TileIndex tile)
{
	return CountBits(MetroPlainRoadBits(tile)) >= 3;
}

/* ---------------------------------------------------------------------------------------------- */
/* Which towns are on screen                                                                      */
/* ---------------------------------------------------------------------------------------------- */

/** Traffic of today's match of the town and its stadium (north tile), or nullptr when there is no match today. */
static const MetroMatchTrafficSpec *GetTownMatch(const Town *t, TileIndex &stadium)
{
	uint8_t level = 0;
	stadium = MetroCityGetMatchDayStadium(t->index, &level);
	if (stadium == INVALID_TILE || level >= std::size(_metro_match_traffic)) return nullptr;
	return &_metro_match_traffic[level];
}

/** Refresh the active towns shown in a viewport; pedestrians only at a close zoom. */
static void UpdateTownsInView()
{
	_towns_in_view.clear();
	if (IsHeadless()) return;
	for (const Window *w : Window::IterateFromBack()) {
		const Viewport *vp = w->viewport;
		if (vp == nullptr || vp->zoom > ZoomLevel::Out4x) continue;
		bool close = vp->zoom <= ZoomLevel::Normal;
		for (const Town *t : Town::Iterate()) {
			if (!MetroCityIsTownActive(t)) continue;
			int margin = (MetroTownRadius(t) + METRO_CARS_VIEW_MARGIN_TILES) * TILE_PIXELS * 2;
			Point pt = RemapCoords2(TileX(t->xy) * TILE_SIZE, TileY(t->xy) * TILE_SIZE);
			if (pt.x + margin < vp->virtual_left || pt.x - margin > vp->virtual_left + vp->virtual_width ||
					pt.y + margin < vp->virtual_top || pt.y - margin > vp->virtual_top + vp->virtual_height) continue;
			bool &ped = _towns_in_view[t->index.base()];
			ped = ped || close;
		}
	}
}

/** Towns whose cars (and people, if true) are on screen now. */
const std::unordered_map<uint16_t, bool> &MetroTownsInView()
{
	return _towns_in_view;
}

/** Share of the town's passengers carried last month, 0..100. */
static uint GetTownCoverage(const Town *t)
{
	uint32_t transported = 0;
	uint32_t produced = 0;
	for (CargoType cargo : CargoSpec::town_production_cargo_mask[TownProductionEffect::Passengers]) {
		auto it = t->GetCargoSupplied(cargo);
		if (it == std::end(t->supplied)) continue;
		transported += it->history[LAST_MONTH].transported;
		produced += it->history[LAST_MONTH].production;
	}
	return produced == 0 ? 0 : std::min<uint>(100, transported * 100 / produced);
}

/** Cars the town has: more residents, more cars; good transport, fewer cars. */
static uint GetTownCarCount(const Town *t)
{
	uint cars = t->cache.population / METRO_CARS_POPULATION_PER_CAR;
	cars = cars * (100 - GetTownCoverage(t) * METRO_CARS_COVERAGE_CUT_PERCENT / 100) / 100;
	uint limit = METRO_CARS_MAX_PER_TOWN;
	TileIndex stadium;
	if (const MetroMatchTrafficSpec *match = GetTownMatch(t, stadium); match != nullptr) {
		/* Match day: the fans come by car too. */
		cars = cars * match->car_percent / 100;
		limit = limit * match->car_percent / 100;
	}
	return std::min<uint>(cars, limit);
}

/** Extra people of the town on the day of a match. */
uint MetroTownMatchCrowd(const Town *t)
{
	TileIndex stadium;
	const MetroMatchTrafficSpec *match = GetTownMatch(t, stadium);
	return match == nullptr ? 0 : match->crowd;
}

/* ---------------------------------------------------------------------------------------------- */
/* Cars                                                                                           */
/* ---------------------------------------------------------------------------------------------- */

static inline uint32_t CellOf(TileIndex tile, uint part) { return tile.base() * 4 + part; }

/** Have the place of a car drawn again. */
static void MarkCarDirty(const MetroCar &car)
{
	if (_metro_underground_view) return;
	Point pt = RemapCoords(car.pos.x, car.pos.y, car.z);
	MarkAllViewportsDirty(pt.x - 16 * ZOOM_BASE, pt.y - 20 * ZOOM_BASE, pt.x + 16 * ZOOM_BASE, pt.y + 10 * ZOOM_BASE);
}

/** Put the car where its progress says. */
static void PlaceCar(MetroCar &car)
{
	const MetroTileWay::Step &step = CarWay(car.in, car.out).steps[car.progress];
	car.pos = {static_cast<int>(TileX(car.tile) * TILE_SIZE) + step.x, static_cast<int>(TileY(car.tile) * TILE_SIZE) + step.y};
	car.z = GetSlopePixelZ(car.pos.x, car.pos.y);
	car.image = step.dir;
}

/** The directions in which the car comes to and leaves the tile number @p i of its way (it ends in the last one). */
static inline DiagDirection WayIn(const MetroCar &car, uint i) { return car.path.Get(i == 0 ? 0 : i - 1); }
static inline DiagDirection WayOut(const MetroCar &car, uint i) { return car.path.Get(std::min(i, car.path.Length() - 1)); }

static bool _ignore_road_vehicles = false; ///< In the console test, where the vehicles of the players stand still.

/** Whether a vehicle of a player stands on one of the quarters. */
static bool IsRoadVehicleOn(TileIndex tile, uint parts)
{
	if (_ignore_road_vehicles) return false;
	return HasVehicleOnTile<VehicleType::Road>(tile, [&](const Vehicle *v) {
		uint part = ((v->x_pos & 0xF) >= 8 ? 1 : 0) | ((v->y_pos & 0xF) >= 8 ? 2 : 0);
		return HasBit(parts, part) && !v->vehstatus.Test(VehState::Hidden);
	});
}

/** Whether a road vehicle of a player comes from behind or is beside the car: the car pulls over, the bus never waits for it. */
static bool IsRoadVehicleBehind(const MetroCar &car)
{
	if (_ignore_road_vehicles || !IsDiagonalDirection(car.image)) return false;
	const DiagDirection dir = DirToDiagDir(car.image);
	const TileIndexDiffC d = TileIndexDiffCByDiagDir(dir);
	auto near = [&](const Vehicle *v) {
		if (v->direction != car.image || v->vehstatus.Test(VehState::Hidden)) return false;
		int behind = (car.pos.x - v->x_pos) * d.x + (car.pos.y - v->y_pos) * d.y;
		int beside = (car.pos.x - v->x_pos) * d.y + (car.pos.y - v->y_pos) * d.x;
		return behind >= -8 && behind <= METRO_CARS_YIELD_PIXELS && abs(beside) <= 4;
	};
	if (HasVehicleOnTile<VehicleType::Road>(car.tile, near)) return true;
	const TileIndex before = TileAddByDiagDir(car.tile, ReverseDiagDir(dir));
	return IsValidTile(before) && HasVehicleOnTile<VehicleType::Road>(before, near);
}

/** Take the next quarter of the way; all of a junction and the first one behind it at once. False if one is not free. */
static bool TakeNextCells(MetroCar &car)
{
	std::array<uint32_t, METRO_CAR_CELLS> wanted;
	uint count = 0;
	uint pos = car.next_path_pos, cell = car.next_cell;
	TileIndex tile = car.next_tile;
	for (uint tiles = 0; tiles < 3; tiles++) {
		if (pos > car.path.Length()) break;                       // The end of the way.
		if (MetroPlainRoadBits(tile) == ROAD_NONE) return false;  // The road is gone.
		const MetroTileWay &way = CarWay(WayIn(car, pos), WayOut(car, pos));
		const bool whole = cell == 0 && tiles < 2 && IsJunction(tile);
		const uint end = pos == car.path.Length() ? 1 : way.cell_count; // It parks in the last tile.
		uint parts = 0;
		for (; cell < end; cell++) {
			SetBit(parts, way.cell_part[cell]);
			wanted[count++] = CellOf(tile, way.cell_part[cell]);
			if (!whole) {
				cell++;
				break;
			}
		}
		if (parts != 0 && IsRoadVehicleOn(tile, parts)) return false;
		if (cell >= end) {
			if (pos < car.path.Length()) tile = TileAddByDiagDir(tile, WayOut(car, pos));
			pos++;
			cell = 0;
		}
		if (!whole && parts != 0) break;
	}
	if (count == 0 || car.held + count > METRO_CAR_CELLS) return false;
	const uint32_t index = static_cast<uint32_t>(&car - _cars.data());
	for (uint i = 0; i < count; i++) {
		if (auto it = _car_cells.find(wanted[i]); it != _car_cells.end() && it->second != index) return false;
	}
	for (uint i = 0; i < count; i++) {
		_car_cells[wanted[i]] = index;
		car.cells[car.held++] = wanted[i];
	}
	car.next_path_pos = static_cast<uint8_t>(pos);
	car.next_cell = static_cast<uint8_t>(cell);
	car.next_tile = tile;
	return true;
}

/** Give back the quarters before number @p first of the car. */
static void ReleaseCells(MetroCar &car, uint first)
{
	for (uint i = 0; i < first; i++) {
		/* A turn may lead through the same quarter again. */
		if (std::find(car.cells.begin() + first, car.cells.begin() + car.held, car.cells[i]) == car.cells.begin() + car.held) _car_cells.erase(car.cells[i]);
	}
	std::copy(car.cells.begin() + first, car.cells.begin() + car.held, car.cells.begin());
	car.held -= first;
	car.at -= std::min<uint>(first, car.at);
}

static void RemoveCar(MetroCar &car)
{
	MarkCarDirty(car);
	ReleaseCells(car, car.held);
	car = {};
	_free_car_slots.push_back(static_cast<uint32_t>(&car - _cars.data()));
	_car_count--;
}

/** Top speed of the cars in road vehicle speed units (0.5 km/h): that of the newest bus on sale, refreshed monthly. */
static uint GetCarSpeed()
{
	int32_t month = CalTime::CurYear().base() * 12 + CalTime::CurMonth();
	if (month == _car_speed_month) return _car_speed;
	_car_speed_month = month;
	const Engine *newest = nullptr;
	for (const Engine *e : Engine::IterateType(VehicleType::Road)) {
		if (!e->IsEnabled() || !e->flags.Test(EngineFlag::Available)) continue;
		if (e->info.misc_flags.Test(EngineMiscFlag::RoadIsTram) || !IsCargoInClass(e->GetDefaultCargoType(), CargoClass::Passengers)) continue;
		if (newest == nullptr || e->intro_date > newest->intro_date) newest = e;
	}
	_car_speed = newest != nullptr ? newest->VehInfo<RoadVehicleInfo>().max_speed : METRO_CARS_FALLBACK_SPEED;
	return _car_speed;
}

/** A new car between a home and a popular place of the town. */
static void SpawnCar(const Town *t)
{
	const MetroTownPlaces *tp = MetroGetTownPlaces(t);
	if (tp == nullptr) return;
	const MetroPlace *home = tp->homes.Pick();
	const MetroPlace *spot = tp->spots.Pick();
	if (home == nullptr || spot == nullptr) return;
	/* Half of the cars drive from home, half back. */
	const bool from_home = InteractiveRandomRange(2) == 0;
	MetroRoadPath full;
	if (!MetroFindRoadPath(from_home ? home->road : spot->road, from_home ? spot->road : home->road, !from_home, full)) return;

	/* It starts and ends beside a kerb, not in a junction. */
	TileIndex start = from_home ? home->road : spot->road;
	uint first = 0;
	while (first < full.Length() && IsJunction(start)) start = TileAddByDiagDir(start, full.Get(first++));
	TileIndex end = start;
	uint length = 0;
	TileIndex tile = start;
	for (uint i = first; i < full.Length(); i++) {
		tile = TileAddByDiagDir(tile, full.Get(i));
		if (!IsJunction(tile)) {
			end = tile;
			length = i + 1 - first;
		}
	}
	if (length < METRO_CARS_MIN_TILES || end == start) return;

	uint32_t slot;
	if (!_free_car_slots.empty()) {
		slot = _free_car_slots.back();
	} else {
		slot = static_cast<uint32_t>(_cars.size());
		_cars.emplace_back();
		_free_car_slots.push_back(slot);
	}
	MetroCar &car = _cars[slot];
	car = {};
	for (uint i = 0; i < length; i++) car.path.Push(full.Get(first + i));
	car.tile = car.next_tile = start;
	car.in = car.out = car.path.Get(0);
	const MetroTileWay &way = CarWay(car.in, car.out);
	car.next_cell = 1; // It pulls out in the second half of the tile.
	car.progress = way.cell_start[1];
	/* With a gap behind it: the car coming there may not be able to stop. */
	if (_car_cells.contains(CellOf(start, way.cell_part[0])) || IsRoadVehicleOn(start, 0xF) || !TakeNextCells(car)) {
		car = {};
		return;
	}
	_free_car_slots.pop_back();
	_car_count++;

	int32_t year = CalTime::CurYear().base();
	std::array<uint8_t, std::size(_metro_car_sprites)> sprites;
	uint count = 0;
	for (uint8_t i = 0; i < std::size(_metro_car_sprites); i++) {
		if (year >= _metro_car_sprites[i].from_year) sprites[count++] = i;
	}
	/* Newer models are more common: take from the newest half of the list. */
	car.sprite = sprites[count / 2 + InteractiveRandomRange(count - count / 2)];
	car.colour = static_cast<uint8_t>(InteractiveRandomRange(METRO_CAR_COLOUR_COUNT));
	car.town = t->index.base();
	car.id = MetroNextActorID();
	PlaceCar(car);
	MarkCarDirty(car);
}

/** Move a car for one tick; returns false when it has to disappear. */
static bool MoveCar(MetroCar &car, uint top_speed)
{
	if ((_tick_counter + car.id) % 4 == 0) {
		const uint8_t aside = IsRoadVehicleBehind(car) ? std::min(car.aside + 1, METRO_CARS_ASIDE_PIXELS) : std::max(car.aside - 1, 0);
		if (aside != car.aside) {
			car.aside = aside;
			MarkCarDirty(car);
		}
	}
	car.speed = std::min<uint32_t>(top_speed * 256, car.speed + std::min(METRO_CARS_MAX_ACCELERATION, METRO_CARS_ACCELERATION / (car.speed / 256 + 1)));
	car.sub_progress += static_cast<uint16_t>(car.speed / 256 * 3 / 4); // As Vehicle::GetAdvanceSpeed.
	car.waited++;
	if (car.sub_progress < METRO_CARS_ADVANCE_PER_PIXEL) return car.waited < METRO_CARS_STUCK_TICKS;

	MarkCarDirty(car);
	bool moved = false;
	while (car.sub_progress >= METRO_CARS_ADVANCE_PER_PIXEL) {
		car.sub_progress -= METRO_CARS_ADVANCE_PER_PIXEL;
		const MetroTileWay &way = CarWay(car.in, car.out);
		uint cell = 0;
		while (cell + 1 < way.cell_count && car.progress >= way.cell_start[cell + 1]) cell++;
		const uint cell_end = cell + 1 < way.cell_count ? way.cell_start[cell + 1] : way.length;
		const uint middle = (way.cell_start[cell] + cell_end) / 2;
		if (car.progress >= middle && car.at > 0) ReleaseCells(car, car.at); // The tail has left the quarter behind.

		if (car.at + 1u >= car.held && !TakeNextCells(car)) {
			if (car.path_pos >= car.path.Length()) {
				if (car.progress >= middle) return false; // Here it parks.
			} else {
				if (car.progress >= middle) {
					/* Wait for the one ahead. */
					car.sub_progress = 0;
					car.speed = 0;
					break;
				}
				car.speed = std::min<uint32_t>(car.speed, (METRO_CARS_QUEUE_SPEED + (middle - car.progress) * METRO_CARS_BRAKE_PER_PIXEL) * 256);
			}
		}
		moved = true;
		car.progress++;
		if (car.progress < way.length) {
			if (car.progress == cell_end) car.at++;
			continue;
		}
		/* On to the next tile. */
		car.tile = TileAddByDiagDir(car.tile, car.out);
		if (MetroPlainRoadBits(car.tile) == ROAD_NONE) return false;
		car.path_pos++;
		car.progress = 0;
		car.at++;
		car.in = car.out;
		car.out = WayOut(car, car.path_pos);
		if (car.in != car.out) car.speed = std::min<uint32_t>(car.speed, top_speed * 256 / 2); // As the buses in a curve.
	}
	if (moved) {
		car.waited = 0;
		PlaceCar(car);
		MarkCarDirty(car);
	}
	return car.waited < METRO_CARS_STUCK_TICKS;
}

static void TickCars()
{
	if (!CarsEnabled()) {
		for (MetroCar &car : _cars) {
			if (car.id != 0) RemoveCar(car);
		}
		return;
	}
	const uint speed = GetCarSpeed();
	for (MetroCar &car : _cars) {
		if (car.id != 0 && !MoveCar(car, speed)) RemoveCar(car);
	}
	if (_tick_counter % METRO_CARS_SPAWN_TICKS != 0) return;

	/* Cars of towns that left the screen disappear; the others get new ones up to their number. */
	static std::unordered_map<uint16_t, uint> per_town;
	per_town.clear();
	for (MetroCar &car : _cars) {
		if (car.id == 0) continue;
		if (_towns_in_view.contains(car.town)) {
			per_town[car.town]++;
		} else {
			RemoveCar(car);
		}
	}
	for (const auto &[town, pedestrians] : _towns_in_view) {
		const Town *t = Town::GetIfValid(town);
		if (t == nullptr) continue;
		const MetroTownPlaces *tp = MetroGetTownPlaces(t);
		if (tp == nullptr) continue;
		const uint wanted = std::min<uint>(GetTownCarCount(t), tp->roads * METRO_CARS_ROAD_SHARE_PERCENT / 100);
		for (uint i = per_town[town]; i < wanted && i < per_town[town] + METRO_CARS_SPAWN_PER_TICK && _car_count < METRO_CARS_MAX_TOTAL; i++) SpawnCar(t);
	}
}

/** The car on a quarter of a tile, or nullptr. */
static const MetroCar *CarOnCell(TileIndex tile, uint part)
{
	auto it = _car_cells.find(CellOf(tile, part));
	return it == _car_cells.end() ? nullptr : &_cars[it->second];
}

/** Number of cars on the tile. */
static uint CountCarsOn(TileIndex tile)
{
	if (_car_count == 0) return 0;
	uint count = 0;
	for (uint part = 0; part < 4; part++) {
		const MetroCar *car = CarOnCell(tile, part);
		if (car != nullptr && car->cells[car->at] == CellOf(tile, part)) count++;
	}
	return count;
}

/* ---------------------------------------------------------------------------------------------- */
/* Jams                                                                                           */
/* ---------------------------------------------------------------------------------------------- */

/** Estimate of the slowdown in the centre of an active town: its cars per road tile. */
static void UpdateJamEstimate(const Town *t)
{
	_town_jam_estimate.erase(t->index.base());
	if (!CarsEnabled() || !MetroCityIsTownActive(t)) return;
	uint cars = GetTownCarCount(t);
	if (cars == 0) return;
	uint radius = MetroTownRadius(t);
	uint roads = 0;
	for (TileIndex tile : SpiralTileSequence(t->xy, 2 * radius + 1)) {
		if (MetroPlainRoadBits(tile) != ROAD_NONE) roads++;
	}
	if (roads == 0) return;
	uint slowdown = cars * METRO_JAM_SLOWDOWN_PER_CAR / roads;
	_town_jam_estimate[t->index.base()] = static_cast<uint8_t>(std::min<uint>(slowdown, METRO_JAM_MAX_SLOWDOWN));
}

/** Each tick a slice of the towns gets its estimate, so every town is refreshed once per #METRO_JAM_ESTIMATE_TICKS. */
static void UpdateJamEstimates(uint slice, uint slices)
{
	if (!CarsEnabled()) {
		_town_jam_estimate.clear();
		return;
	}
	for (const Town *t : Town::Iterate()) {
		if (t->index.base() % slices == slice) UpdateJamEstimate(t);
	}
}

/** Jam on a road tile in percent of speed lost, 0 if none. Only the estimate of the town: the cars exist only on screen, so the game must not depend on them. */
uint MetroTrafficGetJamPercent(TileIndex tile)
{
	if (_town_jam_estimate.empty()) return 0;
	if (MetroPlainRoadBits(tile) == ROAD_NONE) return 0; // Tram-only tiles, stations, depots, bridges: no jams.
	uint16_t town = GetTownIndex(tile).base();
	uint slowdown = 0;
	if (auto it = _town_jam_estimate.find(town); it != _town_jam_estimate.end()) {
		const Town *t = Town::GetIfValid(town);
		if (t != nullptr) {
			bool centre = DistanceMax(t->xy, tile) * 2 <= MetroTownRadius(t);
			slowdown = it->second * (centre ? METRO_JAM_CENTRE_PERCENT : METRO_JAM_OUTSKIRTS_PERCENT) / 100;
			TileIndex stadium;
			const MetroMatchTrafficSpec *match = GetTownMatch(t, stadium);
			if (match != nullptr && DistanceMax(stadium, tile) <= METRO_MATCH_AREA_TILES) slowdown += match->jam_percent;
		}
	}
	return std::min<uint>(slowdown, METRO_JAM_MAX_SLOWDOWN);
}

/** A car for the cinema camera. */
static MetroTrafficActor MakeActor(const MetroCar &car)
{
	bool jammed = CountCarsOn(car.tile) >= 2 || MetroTrafficGetJamPercent(car.tile) >= METRO_JAM_MAX_SLOWDOWN / 2;
	return {car.id, false, car.pos.x, car.pos.y, car.in, jammed, car.town};
}

/** All cars and pedestrians now (only in the towns on screen). */
std::vector<MetroTrafficActor> MetroTrafficListActors()
{
	std::vector<MetroTrafficActor> list;
	for (const MetroCar &car : _cars) {
		if (car.id != 0) list.push_back(MakeActor(car));
	}
	MetroPeopleListActors(list);
	return list;
}

/** The car or pedestrian with the number; false if it is gone. */
bool MetroTrafficFindActor(uint32_t id, MetroTrafficActor &actor)
{
	for (const MetroCar &car : _cars) {
		if (car.id == id && id != 0) {
			actor = MakeActor(car);
			return true;
		}
	}
	return MetroPeopleFindActor(id, actor);
}

/** Jam in the centre of the town in percent of speed lost, for texts and the requests of the mayor. */
uint MetroTrafficGetCentreJamPercent(TownID town)
{
	auto it = _town_jam_estimate.find(town.base());
	return it == _town_jam_estimate.end() ? 0 : std::min<uint>(it->second * METRO_JAM_CENTRE_PERCENT / 100, METRO_JAM_MAX_SLOWDOWN);
}

int MetroTrafficAdjustRoadVehicleSpeed(const RoadVehicle *v, int max_speed)
{
	if (_town_jam_estimate.empty()) return max_speed;
	if (!Company::IsValidHumanID(v->owner)) return max_speed;
	TileIndex tile = v->tile;
	if (RoadTypeIsTram(v->roadtype) && IsTileType(tile, TileType::Road) && GetRoadTypeTram(tile) == ROADTYPE_METRO_TRAM) return max_speed; // Dedicated tram track.
	uint slowdown = MetroTrafficGetJamPercent(tile);
	if (slowdown != 0) max_speed = std::max(1, max_speed * static_cast<int>(100 - slowdown) / 100);
	return max_speed;
}

/* ---------------------------------------------------------------------------------------------- */
/* Ticks and drawing                                                                              */
/* ---------------------------------------------------------------------------------------------- */

static const IntervalTimer<TimerGameTick> _metro_traffic_ticks({TimerGameTick::Priority::None, 1}, [](auto) {
	if ((_tick_counter % 32) == 0) {
		UpdateTownsInView();
		MetroPeopleUpdateView();
	}
	UpdateJamEstimates(_tick_counter % METRO_JAM_ESTIMATE_TICKS, METRO_JAM_ESTIMATE_TICKS);
	MetroPlacesTick();
	TickCars();
	MetroPeopleTick();
});

/** Draw the cars and people on a tile. */
void MetroTrafficDrawTile(const TileInfo *ti)
{
	if (_metro_underground_view) return; // The people under the ground are drawn with the platforms.
	MetroPeopleDrawTile(ti);
	if (_car_count == 0 || !IsTileType(ti->tile, TileType::Road)) return;
	for (uint part = 0; part < 4; part++) {
		const MetroCar *car = CarOnCell(ti->tile, part);
		if (car == nullptr || car->cells[car->at] != CellOf(ti->tile, part)) continue; // Only kept free for it.
		/* Own sprites (stage 10.1) where they exist: 8 directions in the same order. */
		uint dir = to_underlying(car->image);
		SpriteID sprite = MetroSprite(static_cast<MetroSpriteId>(to_underlying(MetroSpriteId::CarFirst) + car->sprite), _metro_car_sprites[car->sprite].sprite + dir, dir);
		Point pos = car->pos;
		if (car->aside != 0 && IsDiagonalDirection(car->image)) {
			/* Towards the kerb: away from the middle of the road. */
			const bool along_x = DiagDirToAxis(DirToDiagDir(car->image)) == Axis::X;
			int &across = along_x ? pos.y : pos.x;
			across += (across & 0xF) >= 8 ? car->aside : -car->aside;
		}
		AddSortableSpriteToDraw(sprite, GetColourPalette(static_cast<Colours>(car->colour)), pos.x, pos.y, car->z, SpriteBounds({-1, -1, 0}, {3, 3, 6}, {1, 1, 0}));
	}
}

/* ---------------------------------------------------------------------------------------------- */
/* Console                                                                                        */
/* ---------------------------------------------------------------------------------------------- */

bool ConMetroTraffic(std::span<std::string_view> argv)
{
	if (argv.empty()) {
		IConsolePrint(CC_HELP, "Metro mod town traffic. Usage: metro_traffic status | test | people | places | buses");
		return true;
	}
	UpdateTownsInView();
	if (argv.size() > 1 && argv[1] == "test") {
		/* For tests: let the cars of the towns on screen drive for a while; whether they touch, how fast they go and what it costs. */
		uint64_t sum = 0, count = 0, overlaps = 0;
		uint fastest = 0, longest_stop = 0;
		std::chrono::steady_clock::duration time{};
		uint64_t waiting = 0, stuck = 0;
		_ignore_road_vehicles = true;
		for (uint tick = 0; tick < 6000; tick++) {
			_tick_counter++; // Only for the rhythm of the new cars; put back below.
			MetroPlacesTick();
			auto begin = std::chrono::steady_clock::now();
			TickCars();
			if (tick < 1000) continue;
			time += std::chrono::steady_clock::now() - begin;
			for (size_t i = 0; i < _cars.size(); i++) {
				const MetroCar &car = _cars[i];
				if (car.id == 0) continue;
				sum += car.speed / 256;
				count++;
				fastest = std::max<uint>(fastest, car.speed / 256);
				longest_stop = std::max<uint>(longest_stop, car.waited);
				if (car.waited > 32) waiting++;
				if (car.waited + 1u == METRO_CARS_STUCK_TICKS) stuck++;
				if (tick % 4 != 0) continue;
				for (size_t j = i + 1; j < _cars.size(); j++) {
					if (_cars[j].id != 0 && abs(car.pos.x - _cars[j].pos.x) < 5 && abs(car.pos.y - _cars[j].pos.y) < 5) overlaps++;
				}
			}
		}
		_tick_counter -= 6000;
		_ignore_road_vehicles = false;
		IConsolePrint(CC_INFO, "standing {}% of the time, {} cars gave up", count == 0 ? 0 : waiting * 100 / count, stuck);
		IConsolePrint(CC_INFO, "cars {}, average {} km/h, fastest {} km/h, bus {} km/h, longest stop {} ticks, overlapping pairs per tick {:.3f}, {:.2f} us per tick", _car_count, count == 0 ? 0 : sum / count / 2, fastest / 2, GetCarSpeed() / 2,
				longest_stop, overlaps / 1250.0, std::chrono::duration<double, std::micro>(time).count() / 5000);
		return true;
	}
	if (argv.size() > 1 && argv[1] == "people") {
		MetroPeopleUpdateView();
		MetroPeopleConsoleTest();
		return true;
	}
	if (argv.size() > 1 && argv[1] == "buses") {
		/* For tests: a sum over the road vehicles, which must not depend on what is on screen. */
		uint64_t sum = 0, speed = 0, count = 0, slowed = 0;
		std::map<uint16_t, uint> near_town;
		for (const RoadVehicle *v : RoadVehicle::Iterate()) {
			if (!v->IsFrontEngine()) continue;
			count++;
			speed += v->cur_speed;
			if (Company::IsValidHumanID(v->owner)) near_town[ClosestTownFromTile(v->tile, UINT_MAX)->index.base()]++;
			if (MetroTrafficGetJamPercent(v->tile) != 0) slowed++;
			for (uint64_t part : {static_cast<uint64_t>(v->index.base()), static_cast<uint64_t>(v->x_pos), static_cast<uint64_t>(v->y_pos), static_cast<uint64_t>(v->cur_speed)}) sum = sum * 1000003 + part;
		}
		IConsolePrint(CC_INFO, "tick {}: road vehicles {}, in a jam {}, speed sum {}, state {:016X}, cars on screen {}, towns on screen {}", _tick_counter, count, slowed, speed, sum, _car_count, _towns_in_view.size());
		for (const auto &[town, number] : near_town) {
			if (number >= 4) IConsolePrint(CC_DEFAULT, "  town {} at ({}, {}): {} road vehicles of players", town, TileX(Town::Get(town)->xy), TileY(Town::Get(town)->xy), number);
		}
		return true;
	}
	if (argv.size() > 1 && argv[1] == "places") {
		for (const auto &[town, close] : _towns_in_view) {
			MetroPlacesTick();
			MetroPlacesConsoleList(Town::Get(town));
		}
		return true;
	}
	for (uint slice = 0; slice < METRO_JAM_ESTIMATE_TICKS; slice++) UpdateJamEstimates(slice, METRO_JAM_ESTIMATE_TICKS);
	IConsolePrint(CC_INFO, "cars {} (setting {}, speed {} km/h), towns on screen {}", _car_count, CarsEnabled() ? "on" : "off", GetCarSpeed() / 2, _towns_in_view.size());
	MetroPeopleConsoleStatus();
	for (const auto &[town, slowdown] : _town_jam_estimate) {
		const Town *t = Town::Get(town);
		TileIndex stadium;
		const MetroMatchTrafficSpec *match = GetTownMatch(t, stadium);
		uint centre = std::min<uint>(slowdown * METRO_JAM_CENTRE_PERCENT / 100, METRO_JAM_MAX_SLOWDOWN);
		IConsolePrint(CC_DEFAULT, "town {} at ({}, {}): cars wanted {}, pedestrians wanted {}, jam in the centre {}%{}", town, TileX(t->xy), TileY(t->xy), GetTownCarCount(t),
				MetroPeopleWanted(t), centre, _towns_in_view.contains(town) ? ", on screen" : "");
		if (match != nullptr) IConsolePrint(CC_DEFAULT, "  match day at ({}, {}): +{}% jam near the stadium", TileX(stadium), TileY(stadium), match->jam_percent);
	}
	return true;
}
