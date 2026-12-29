/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/**
 * @file metro_power.cpp Metro mod: power grid.
 *
 * Chain: fuel -> plant -> power lines -> substations -> consumers. A network is everything of one company that touches:
 * power line tiles, grid buildings (plants, substations, vent shafts) and vanilla coal power stations (industries).
 * Only these consumers exist: vent shafts of the metro, trams and electric trains (rail types with catenary, maglev) of
 * human players. A substation feeds vent shafts in a square of #METRO_POWER_SUBSTATION_RADIUS tiles around it, and all
 * the track that is joined with a piece of track in that square.
 * When the plants and batteries of a network give less than the demand, the ventilation is fed first (the order can be
 * swapped per company) and all tracks get the same share of the rest: the trains slow down. Below #METRO_POWER_MIN_SHARE
 * whole substations are cut off one by one; an electric engine of a cut-off substation loses its traction.
 * A town with a house in the area of a working substation is glad: it grows faster and likes the owner more.
 */

#include "stdafx.h"
#include "metro_power.h"
#include "metro_power_cmd.h"
#include "metro_sprites.h"
#include "cargotype.h"
#include "bridge_map.h"
#include "clear_map.h"
#include "command_func.h"
#include "company_base.h"
#include "company_func.h"
#include "console_func.h"
#include "console_type.h"
#include "date_func.h"
#include "economy_func.h"
#include "industry.h"
#include "industry_cmd.h"
#include "industry_map.h"
#include "landscape_cmd.h"
#include "news_func.h"
#include "window_gui.h"
#include "object.h"
#include "object_base.h"
#include "newgrf_object.h"
#include "object_map.h"
#include "rail.h"
#include "rail_map.h"
#include "road_map.h"
#include "road_cmd.h"
#include "roadveh.h"
#include "settings_type.h"
#include "station_base.h"
#include "station_cmd.h"
#include "newgrf_station.h"
#include "strings_func.h"
#include "gfx_func.h"
#include "landscape.h"
#include "texteff.hpp"
#include "slope_func.h"
#include "signal_func.h"
#include "metro_overlay.h"
#include "tunnelbridge_cmd.h"
#include "tunnelbridge_map.h"
#include "metro_underground.h"
#include "tile_cmd.h"
#include "town.h"
#include "town_map.h"
#include "train.h"
#include "engine_base.h"
#include "engine_func.h"
#include "rail_cmd.h"
#include "vehicle_cmd.h"
#include "vehicle_func.h"
#include "network/network_type.h"
#include "tree_map.h"
#include "viewport_func.h"
#include "water_map.h"
#include "window_func.h"
#include "core/backup_type.hpp"
#include "core/string_consumer.hpp"
#include "timer/timer.h"
#include "timer/timer_game_calendar.h"
#include "timer/timer_game_tick.h"
#include "table/metro_power_tables.h"
#include "metro_elevated.h"
#include "table/strings.h"

#include <algorithm>
#include <chrono>
#include <set>
#include <unordered_map>
#include <unordered_set>

#include <optional>

#include "safeguards.h"

std::map<uint32_t, uint8_t> _metro_power_lines;
std::vector<MetroPowerPlantState> _metro_power_plants;
std::map<uint8_t, MetroPowerCompanyState> _metro_power_companies;
std::map<uint32_t, uint32_t> _metro_power_batteries;

/** Index of the vanilla coal power station among the original industry types (IT_POWER_STATION). */
static constexpr IndustryType METRO_VANILLA_POWER_STATION = 1;

/** One network of the grid; rebuilt when the grid changes, not saved. */
struct PowerNetwork {
	CompanyID owner = CompanyID::Invalid();
	uint line_tiles = 0;
	std::vector<uint32_t> plants;      ///< Plant objects.
	std::vector<uint32_t> substations; ///< Substation objects.
	std::vector<uint32_t> vents;       ///< Vent shaft objects.
	std::vector<uint32_t> industries;  ///< Vanilla power stations.

	/* Results of the last update. */
	uint32_t capacity_kw = 0;
	uint32_t nominal_kw = 0;
	uint32_t vent_demand_kw = 0;
	uint32_t track_demand_kw = 0;
	uint32_t supplied_kw = 0;
	uint32_t peak_kw = 0;       ///< Demand if every train pulls at once.
	uint32_t battery_kw = 0;    ///< Part of the supply that comes from the batteries.
	uint track_percent = 100;   ///< Share of their demand that the tracks get.
	std::vector<uint32_t> fed_vents;   ///< Vent shafts covered by the substations of this network.
};

/** Runtime state of a substation. */
struct SubstationState {
	int network = -1;
	uint32_t demand_kw = 0;
	uint32_t peak_kw = 0;      ///< Demand if every train here pulls at once.
	bool live = false;         ///< Its network has any power to give.
	bool powered = false;
	uint8_t percent = 0;       ///< Share of the demand that is fed.
	uint trains = 0;
	uint trains_unpowered = 0;
};

/** Runtime state of a vent shaft. */
struct VentState {
	int network = -1;  ///< Network of the substation that feeds it, -1 if none covers it.
	bool grid = false;
	bool diesel = false;
};

static std::vector<PowerNetwork> _networks;
static std::unordered_map<uint32_t, int> _object_network;        ///< Grid object -> network.
static std::unordered_map<uint32_t, int> _line_network;          ///< Power line tile -> network (for the map modes).
static std::unordered_map<uint32_t, uint> _industry_networks;    ///< Power station -> number of networks it feeds.
static std::unordered_map<uint32_t, SubstationState> _substations;
static std::unordered_map<uint32_t, VentState> _vents;
static std::unordered_map<uint32_t, uint8_t> _train_power_percent; ///< Trains and trams with less than full power.
static std::unordered_set<uint32_t> _train_stop_news;            ///< Trains already reported as stopped without power.
static std::map<uint8_t, TileIndex> _company_blackout;          ///< Companies with a blackout going on, and a cut-off substation of it.
static std::map<uint16_t, CompanyMask> _town_power;              ///< Towns with electricity, and the companies that give it; found once a day.
static bool _topology_dirty = true;

/** Substations of each company with their tile, for the coverage search. */
using SubstationList = std::vector<std::pair<uint32_t, TileIndex>>;
static std::map<uint8_t, SubstationList> _company_substations;

/** Joined track that substations reach: tile and kind (#TrackKey) -> index of its #_section_substations. Found again at every update. */
static std::unordered_map<uint64_t, uint32_t> _track_sections;
static std::vector<std::map<uint8_t, SubstationList>> _section_substations; ///< Substations at each section, by company.

/* Only for this player: news and signs, nothing of the game depends on them. */
static std::map<std::pair<uint8_t, uint32_t>, uint32_t> _plant_average_kw; ///< Plant (kind, id) -> average load, for the days its fuel lasts.
static std::set<std::pair<uint8_t, uint32_t>> _fuel_warned;                ///< Plants reported to run out of fuel.
static std::set<uint32_t> _load_warned;                                    ///< Networks (by their first substation) reported to be near the limit.
static std::set<uint16_t> _town_news;                                       ///< Towns that have celebrated their electricity already.
static uint64_t _shortage_news_tick = 0;                                   ///< When the last shortage was reported, 0 for never.
struct TrainSign {
	TextEffectID effect;
	int x;
	int y;
};
static std::map<uint32_t, TrainSign> _train_signs;                         ///< "No power" over the trains that stand.

/* ---------------------------------------------------------------------------------------------- */
/* Buildings                                                                                      */
/* ---------------------------------------------------------------------------------------------- */

static_assert(OBJECT_METRO_GAS_PLANT == OBJECT_METRO_SUBSTATION + to_underlying(MetroPowerBuilding::GasPlant));
static_assert(OBJECT_METRO_VENT_SHAFT == OBJECT_METRO_SUBSTATION + to_underlying(MetroPowerBuilding::VentShaft));
static_assert(METRO_POWER_BUILDING_COUNT == METRO_POWER_OBJECT_COUNT + 1); // And the dam.

static const MetroPowerBuildingSpec &GetBuildingSpec(MetroPowerBuilding building)
{
	return _metro_power_building_specs[to_underlying(building)];
}

bool IsMetroPowerObject(ObjectType type)
{
	return (type >= OBJECT_METRO_SUBSTATION && type < OBJECT_METRO_SUBSTATION + METRO_POWER_OBJECT_COUNT) || type == OBJECT_METRO_HYDRO_DAM;
}

MetroPowerBuilding GetMetroPowerBuildingOfObject(ObjectType type)
{
	if (type == OBJECT_METRO_HYDRO_DAM) return MetroPowerBuilding::HydroDam;
	return static_cast<MetroPowerBuilding>(type - OBJECT_METRO_SUBSTATION);
}

StringID GetMetroPowerBuildingName(MetroPowerBuilding building)
{
	return GetBuildingSpec(building).name;
}

Money GetMetroPowerBuildingCost(MetroPowerBuilding building)
{
	return _price[Price::TownAction] * GetBuildingSpec(building).cost_factor >> 8;
}

int32_t GetMetroPowerBuildingIntroYear(MetroPowerBuilding building)
{
	return GetBuildingSpec(building).intro_year;
}

bool IsMetroPowerBuildingAvailable(MetroPowerBuilding building)
{
	return CalTime::CurYear().base() >= GetBuildingSpec(building).intro_year;
}

uint32_t GetMetroPowerBuildingPowerKw(MetroPowerBuilding building)
{
	return GetBuildingSpec(building).power_kw;
}

Money GetMetroPowerLineCost()
{
	return _price[Price::BuildRail] * METRO_POWER_LINE_COST_FACTOR;
}

/** Grid object with the index, or nullptr. */
static const Object *GetPowerObject(uint32_t index)
{
	const Object *o = Object::GetIfValid(index);
	return (o != nullptr && IsMetroPowerObject(o->type)) ? o : nullptr;
}

/** Grid object on the tile, or nullptr. */
static const Object *GetPowerObjectAt(TileIndex tile)
{
	if (!IsTileType(tile, TileType::Object)) return nullptr;
	const Object *o = Object::GetByTile(tile);
	return IsMetroPowerObject(o->type) ? o : nullptr;
}

static MetroPowerBuilding GetBuilding(const Object *o)
{
	return GetMetroPowerBuildingOfObject(o->type);
}

bool IsMetroPowerStationIndustry(const Industry *i)
{
	const IndustrySpec *spec = GetIndustrySpec(i->type);
	IndustryType original = i->type < NEW_INDUSTRYOFFSET ? i->type : spec->grf_prop.subst_id;
	if (original != METRO_VANILLA_POWER_STATION) return false;
	CargoType coal = GetCargoTypeByLabel(CT_COAL);
	return IsValidCargoType(coal) && i->GetCargoAcceptedIndex(coal) >= 0;
}

/* ---------------------------------------------------------------------------------------------- */
/* Plants whose power depends on the place                                                        */
/* ---------------------------------------------------------------------------------------------- */

bool IsMetroPowerPlaceDependent(MetroPowerBuilding building)
{
	return building == MetroPowerBuilding::WindPlant || building == MetroPowerBuilding::HydroDam;
}

/** Tiles of the map around the tile. */
static TileArea GetTilesAround(TileIndex tile, int radius)
{
	return TileArea(tile, 1, 1).Expand(radius);
}

/** Power of a wind farm on the tile: more on high ground and at the water, less between houses. */
static uint32_t GetWindKw(TileIndex tile)
{
	int kw = METRO_POWER_WIND_BASE_KW + METRO_POWER_WIND_KW_PER_LEVEL * GetTileMaxZ(tile);
	uint water = 0;
	for (TileIndex t : GetTilesAround(tile, METRO_POWER_WIND_WATER_RADIUS)) water += IsTileType(t, TileType::Water) ? 1 : 0;
	if (water >= METRO_POWER_WIND_WATER_TILES) kw += METRO_POWER_WIND_WATER_KW;
	for (TileIndex t : GetTilesAround(tile, METRO_POWER_WIND_HOUSE_RADIUS)) kw -= IsTileType(t, TileType::House) ? METRO_POWER_WIND_HOUSE_KW : 0;
	return Clamp<int>(kw, METRO_POWER_WIND_MIN_KW, GetBuildingSpec(MetroPowerBuilding::WindPlant).power_kw);
}

/**
 * Where a dam can stand: a river tile on a slope with water above it.
 * @param tile the tile
 * @param[out] lower the side the water falls to
 */
static bool GetDamSite(TileIndex tile, DiagDirection &lower)
{
	if (!IsTileType(tile, TileType::Water) || !IsWaterTile(tile) || GetWaterClass(tile) != WaterClass::River) return false;
	const DiagDirection upper = GetInclinedSlopeDirection(GetTileSlope(tile));
	if (upper == DiagDirection::Invalid) return false;
	lower = ReverseDiagDir(upper);
	const TileIndex above = TileAddByDiagDir(tile, upper);
	return IsValidTile(above) && IsTileType(above, TileType::Water) && IsWaterTile(above);
}

/** Power of a dam: the water that stands above it, shared with the other dams that hold it. */
static uint32_t GetHydroKw(TileIndex tile, DiagDirection lower)
{
	const TileIndex start = TileAddByDiagDir(tile, ReverseDiagDir(lower));
	const int level = GetTileMaxZ(tile);
	auto is_water = [&](TileIndex t) { return IsValidTile(t) && IsTileType(t, TileType::Water) && IsWaterTile(t) && GetTileZ(t) >= level; };
	uint dams = 1;
	std::vector<TileIndex> water;
	if (is_water(start)) water.push_back(start);
	std::unordered_set<uint32_t> seen{start.base()};
	for (size_t i = 0; i < water.size() && water.size() < METRO_POWER_HYDRO_MAX_TILES; i++) {
		for (DiagDirection dir : EnumRange(DiagDirection::End)) {
			const TileIndex next = TileAddByDiagDir(water[i], dir);
			if (!IsValidTile(next)) continue;
			/* Another dam that holds this water stands where it falls. */
			if (next != tile && IsTileType(next, TileType::Object)) {
				const Object *o = Object::GetByTile(next);
				if (o->type == OBJECT_METRO_HYDRO_DAM && static_cast<DiagDirection>(o->view) == dir) dams++;
			}
			if (!is_water(next) || !seen.insert(next.base()).second) continue;
			water.push_back(next);
		}
	}
	const int kw = METRO_POWER_HYDRO_BASE_KW + static_cast<int>(water.size()) * METRO_POWER_HYDRO_KW_PER_TILE / static_cast<int>(dams);
	return std::min<uint32_t>(kw, GetBuildingSpec(MetroPowerBuilding::HydroDam).power_kw);
}

/** Output of a plant that burns nothing, in 1/1000 of nominal. */
static uint16_t GetPlaceOutput(const Object *o)
{
	const MetroPowerBuilding building = GetBuilding(o);
	if (!IsMetroPowerPlaceDependent(building)) return 1000;
	const uint32_t kw = building == MetroPowerBuilding::WindPlant ? GetWindKw(o->location.tile) : GetHydroKw(o->location.tile, static_cast<DiagDirection>(o->view));
	return static_cast<uint16_t>(kw * 1000 / GetBuildingSpec(building).power_kw);
}

/** What a wind farm or dam would give on the tile, shown before it is built. */
std::string MetroPowerGetPlaceText(MetroPowerBuilding building, TileIndex tile)
{
	const uint32_t most = GetBuildingSpec(building).power_kw;
	if (building == MetroPowerBuilding::WindPlant) return GetString(STR_METRO_POWER_PLACE_WIND, GetWindKw(tile), most);
	DiagDirection lower;
	if (!GetDamSite(tile, lower)) return GetString(STR_METRO_POWER_PLACE_NO_DAM);
	return GetString(STR_METRO_POWER_PLACE_HYDRO, GetHydroKw(tile, lower), most);
}

/* ---------------------------------------------------------------------------------------------- */
/* Plant states                                                                                   */
/* ---------------------------------------------------------------------------------------------- */

static MetroPowerPlantState *FindPlantState(uint8_t kind, uint32_t id)
{
	for (MetroPowerPlantState &state : _metro_power_plants) {
		if (state.kind == kind && state.id == id) return &state;
	}
	return nullptr;
}

/** State of a plant, created when missing. Plants burning fuel start without output. */
static MetroPowerPlantState &GetPlantState(uint8_t kind, uint32_t id, bool needs_fuel)
{
	if (MetroPowerPlantState *state = FindPlantState(kind, id); state != nullptr) return *state;
	MetroPowerPlantState &state = _metro_power_plants.emplace_back();
	state.kind = kind;
	state.id = id;
	state.output = needs_fuel ? 0 : 1000;
	return state;
}

static MetroPowerPlantState &GetObjectPlantState(const Object *o)
{
	return GetPlantState(0, o->index.base(), GetBuildingSpec(GetBuilding(o)).fuel != CT_INVALID);
}

static MetroPowerPlantState &GetIndustryPlantState(const Industry *i)
{
	return GetPlantState(1, i->index.base(), true);
}

/** Nominal output of a plant state. */
static uint32_t GetPlantNominalKw(const MetroPowerPlantState &state)
{
	if (state.kind == 1) return METRO_POWER_COAL_STATION_KW;
	const Object *o = GetPowerObject(state.id);
	return o == nullptr ? 0 : GetBuildingSpec(GetBuilding(o)).power_kw;
}

static uint16_t GetPlantFuelPerMonth(const MetroPowerPlantState &state)
{
	if (state.kind == 1) return METRO_POWER_COAL_PER_MONTH;
	const Object *o = GetPowerObject(state.id);
	return o == nullptr ? 0 : GetBuildingSpec(GetBuilding(o)).fuel_per_month;
}

static uint32_t GetPlantCapacityKw(const MetroPowerPlantState &state)
{
	return static_cast<uint32_t>(static_cast<uint64_t>(GetPlantNominalKw(state)) * state.output / 1000);
}

void MetroPowerOnIndustryCargo(Industry *i)
{
	if (!IsMetroPowerStationIndustry(i)) return;
	const IndustrySpec *spec = GetIndustrySpec(i->type);
	/* Industries with production callbacks keep the cargo themselves; only the plain vanilla station is read. */
	if (spec->callback_mask != IndustryCallbackMasks{}) return;
	CargoType coal = GetCargoTypeByLabel(CT_COAL);
	for (const auto &acc : i->Accepted()) {
		if (acc.cargo != coal || acc.waiting == 0) continue;
		MetroPowerPlantState &state = GetIndustryPlantState(i);
		state.fuel = std::min<uint32_t>(state.fuel + acc.waiting, METRO_POWER_FUEL_STOCK_MAX);
		SetWindowDirty(WindowClass::IndustryView, i->index);
	}
}

void MetroPowerOnCargoDelivered(const Station *st, CargoType cargo, uint amount)
{
	if (amount == 0) return;
	std::vector<const Object *> plants;
	for (const Object *o : Object::Iterate()) {
		if (!IsMetroPowerObject(o->type) || GetTileOwner(o->location.tile) != st->owner) continue;
		CargoLabel fuel = GetBuildingSpec(GetBuilding(o)).fuel;
		if (fuel == CT_INVALID || GetCargoTypeByLabel(fuel) != cargo) continue;
		for (TileIndex tile : o->location) {
			if (st->TileIsInCatchment(tile)) {
				plants.push_back(o);
				break;
			}
		}
	}
	if (plants.empty()) return;
	uint share = amount / static_cast<uint>(plants.size());
	uint rest = amount % static_cast<uint>(plants.size());
	for (const Object *o : plants) {
		MetroPowerPlantState &state = GetObjectPlantState(o);
		state.fuel = std::min<uint32_t>(state.fuel + share + (rest > 0 ? 1 : 0), METRO_POWER_FUEL_STOCK_MAX);
		if (rest > 0) rest--;
	}
	InvalidateWindowClassesData(WindowClass::MetroPowerNetwork);
}

bool MetroPowerAddAcceptedCargo(TileIndex tile, CargoArray &acceptance, CargoTypes &always_accepted)
{
	const Object *o = GetPowerObjectAt(tile);
	if (o == nullptr) return false;
	CargoLabel fuel = GetBuildingSpec(GetBuilding(o)).fuel;
	if (fuel == CT_INVALID) return true;
	CargoType cargo = GetCargoTypeByLabel(fuel);
	if (IsValidCargoType(cargo)) {
		acceptance[cargo] += 8;
		always_accepted.Set(cargo);
	}
	return true;
}

/** Work out again what the wind farms and dams give. */
static void UpdatePlaceOutputs()
{
	for (const Object *o : Object::Iterate()) {
		if (IsMetroPowerObject(o->type) && IsMetroPowerPlaceDependent(GetBuilding(o))) GetObjectPlantState(o).output = GetPlaceOutput(o);
	}
}

/** Daily: burn fuel by the load of the last update; without fuel the output fades within a month. */
static void UpdatePlantsDaily()
{
	/* Drop states of plants that are gone. */
	std::erase_if(_metro_power_plants, [](const MetroPowerPlantState &state) {
		if (state.kind == 1) {
			const Industry *i = Industry::GetIfValid(state.id);
			return i == nullptr || !IsMetroPowerStationIndustry(i);
		}
		const Object *o = GetPowerObject(state.id);
		return o == nullptr || GetBuildingSpec(GetBuilding(o)).role != MetroPowerRole::Plant;
	});

	for (MetroPowerPlantState &state : _metro_power_plants) {
		uint16_t per_month = GetPlantFuelPerMonth(state);
		if (per_month == 0) {
			state.output = GetPlaceOutput(Object::Get(state.id)); // Hills, water and houses change.
			continue;
		}
		uint32_t nominal = std::max<uint32_t>(GetPlantNominalKw(state), 1);
		state.burn_progress += static_cast<uint32_t>(static_cast<uint64_t>(per_month) * 1000 * std::min(state.used_kw, nominal) / nominal);
		while (state.burn_progress >= 30 * 1000 && state.fuel > 0) {
			state.fuel--;
			state.burn_progress -= 30 * 1000;
		}
		if (state.fuel > 0) {
			state.output = 1000;
		} else {
			state.burn_progress = 0;
			uint16_t fade = 1000 / METRO_POWER_NO_FUEL_FADE_DAYS;
			state.output = state.output > fade ? state.output - fade : 0;
		}
	}
}

/* ---------------------------------------------------------------------------------------------- */
/* Power lines                                                                                    */
/* ---------------------------------------------------------------------------------------------- */

bool HasMetroPowerLine(TileIndex tile)
{
	return !_metro_power_lines.empty() && _metro_power_lines.contains(tile.base());
}

/** Owner of a pylon. */
static inline uint8_t LineOwner(uint8_t line)
{
	return line & METRO_POWER_LINE_OWNER_MASK;
}

static inline uint8_t SpanBit(Axis axis)
{
	return axis == Axis::X ? METRO_POWER_LINE_SPAN_X : METRO_POWER_LINE_SPAN_Y;
}

/** The tile @p steps tiles from @p tile along the axis, INVALID_TILE outside the map. */
static TileIndex TileAlong(TileIndex tile, Axis axis, int steps)
{
	return TileAddWrap(tile, axis == Axis::X ? steps : 0, axis == Axis::X ? 0 : steps);
}

/** The nearest pylon of the owner along the axis within a span; @p dir +1 or -1. Returns its distance, 0 for none. */
static int FindPylon(TileIndex tile, Axis axis, int dir, uint8_t owner)
{
	for (int d = 1; d <= METRO_POWER_LINE_MAX_SPAN; d++) {
		TileIndex t = TileAlong(tile, axis, d * dir);
		if (t == INVALID_TILE) return 0;
		auto it = _metro_power_lines.find(t.base());
		if (it != _metro_power_lines.end() && LineOwner(it->second) == owner) return d;
	}
	return 0;
}

/** Length of the span from the pylon @p tile along the axis (@p dir +1 or -1), 0 for none. Neighbour pylons are no span. */
static int GetSpanLength(TileIndex tile, Axis axis, int dir, uint8_t owner)
{
	int d = FindPylon(tile, axis, dir, owner);
	if (d < 2) return 0;
	TileIndex start = dir > 0 ? tile : TileAlong(tile, axis, -d);
	auto it = _metro_power_lines.find(start.base());
	return it != _metro_power_lines.end() && LineOwner(it->second) == owner && (it->second & SpanBit(axis)) != 0 ? d : 0;
}

/**
 * The span of the owner that passes over the tile along the axis (no pylon of the owner on it).
 * @param[out] behind distance back to the pylon where it starts.
 * @return its length, 0 for none.
 */
static int GetSpanAbove(TileIndex tile, Axis axis, uint8_t owner, int &behind)
{
	behind = FindPylon(tile, axis, -1, owner);
	if (behind == 0 || behind >= METRO_POWER_LINE_MAX_SPAN) return 0;
	int length = GetSpanLength(TileAlong(tile, axis, -behind), axis, 1, owner);
	return length > behind ? length : 0;
}

static void MarkSpanDirty(TileIndex start, Axis axis, int length)
{
	for (int d = 0; d <= length; d++) MarkTileDirtyByTile(TileAlong(start, axis, d));
}

/** Put up a pylon; a span that passes over the tile now rests on it. */
static void AddPylon(TileIndex tile, uint8_t owner)
{
	uint8_t line = owner;
	for (Axis axis : {Axis::X, Axis::Y}) {
		int behind;
		int length = GetSpanAbove(tile, axis, owner, behind);
		if (length == 0) continue;
		if (behind < 2) _metro_power_lines[TileAlong(tile, axis, -behind).base()] &= ~SpanBit(axis);
		if (length - behind >= 2) line |= SpanBit(axis);
	}
	_metro_power_lines[tile.base()] = line;
	MarkTileDirtyByTile(tile);
}

/** Take down a pylon with its spans. */
static void RemovePylon(TileIndex tile)
{
	auto it = _metro_power_lines.find(tile.base());
	if (it == _metro_power_lines.end()) return;
	uint8_t owner = LineOwner(it->second);
	for (Axis axis : {Axis::X, Axis::Y}) {
		if (int length = GetSpanLength(tile, axis, 1, owner); length != 0) MarkSpanDirty(tile, axis, length);
		if (int length = GetSpanLength(tile, axis, -1, owner); length != 0) {
			TileIndex start = TileAlong(tile, axis, -length);
			_metro_power_lines[start.base()] &= ~SpanBit(axis);
			MarkSpanDirty(start, axis, length);
		}
	}
	_metro_power_lines.erase(it);
	MarkTileDirtyByTile(tile);
}

/** Tiles of line that belong to a pylon: its own and those under the spans that start on it. */
static uint GetLineLength(TileIndex tile, uint8_t line)
{
	uint length = 1;
	for (Axis axis : {Axis::X, Axis::Y}) {
		if (int span = GetSpanLength(tile, axis, 1, LineOwner(line)); span != 0) length += span - 1;
	}
	return length;
}

/** Whether a pylon can stand on the tile: open land, roads, rails and water, not buildings. */
static CommandCost CheckPowerLineTile(TileIndex tile)
{
	switch (GetTileType(tile)) {
		case TileType::Clear:
		case TileType::Trees:
			return CommandCost();

		case TileType::Railway:
			if (IsRailDepot(tile)) return CommandCost(STR_METRO_POWER_ERR_BUILDING);
			return CommandCost();

		case TileType::Road:
			if (IsRoadDepot(tile)) return CommandCost(STR_METRO_POWER_ERR_BUILDING);
			return CommandCost();

		case TileType::Water:
			if (IsShipDepot(tile) || IsLock(tile)) return CommandCost(STR_METRO_POWER_ERR_BUILDING);
			return CommandCost();

		default:
			return CommandCost(STR_METRO_POWER_ERR_BUILDING);
	}
}

/** Remove power lines whose tile got a building or whose owner is gone. */
static void ValidatePowerLines()
{
	std::vector<TileIndex> gone;
	for (const auto &[t, line] : _metro_power_lines) {
		TileIndex tile{t};
		if (tile < Map::Size() && Company::IsValidID(CompanyID{LineOwner(line)}) && CheckPowerLineTile(tile).Succeeded()) continue;
		gone.push_back(tile);
	}
	for (TileIndex tile : gone) {
		_topology_dirty = true;
		if (tile >= Map::Size()) {
			_metro_power_lines.erase(tile.base());
			continue;
		}
		const uint8_t owner = LineOwner(_metro_power_lines[tile.base()]);
		/* The pylons on both sides stay joined when they are near enough, else the line is broken. */
		auto joined = [&](Axis axis, int dir) { return FindPylon(tile, axis, dir, owner) == 1 ? 1 : GetSpanLength(tile, axis, dir, owner); };
		std::vector<std::tuple<TileIndex, Axis, int>> spans;
		bool broken = false;
		for (Axis axis : {Axis::X, Axis::Y}) {
			int back = joined(axis, -1);
			int front = joined(axis, 1);
			if (back != 0 && front != 0 && back + front <= METRO_POWER_LINE_MAX_SPAN) {
				spans.emplace_back(TileAlong(tile, axis, -back), axis, back + front);
			} else if (back != 0 || front != 0) {
				broken = true;
			}
		}
		RemovePylon(tile);
		for (auto [start, axis, length] : spans) {
			_metro_power_lines[start.base()] |= SpanBit(axis);
			MarkSpanDirty(start, axis, length);
		}
		if (broken && CompanyID{owner} == _local_company) AddTileNewsItem(GetEncodedString(STR_METRO_POWER_NEWS_LINE_BROKEN), NewsType::Advice, tile);
	}
	std::erase_if(_metro_power_companies, [](const auto &it) { return !Company::IsValidID(CompanyID{it.first}); });
}

static bool LineConnects(TileIndex next, uint8_t owner);

/** Remove the pylons on the tiles and the spans over them. */
static CommandCost RemovePowerLine(DoCommandFlags flags, const TileArea &area)
{
	CommandCost cost(ExpensesType::Construction);
	CommandCost last_error(STR_METRO_POWER_ERR_NO_LINE);
	const uint8_t owner = _current_company.base();
	std::vector<TileIndex> pylons;
	std::set<std::pair<uint32_t, Axis>> spans; // Spans whose pylons stay.
	for (TileIndex t : area) {
		auto it = _metro_power_lines.find(t.base());
		if (it != _metro_power_lines.end()) {
			if (LineOwner(it->second) == owner) {
				pylons.push_back(t);
				continue;
			}
			last_error = CommandCost(STR_METRO_POWER_ERR_NOT_OWNER);
		}
		for (Axis axis : {Axis::X, Axis::Y}) {
			int behind;
			int length = GetSpanAbove(t, axis, owner, behind);
			if (length == 0) continue;
			TileIndex start = TileAlong(t, axis, -behind);
			if (area.Contains(start) || area.Contains(TileAlong(start, axis, length))) continue;
			spans.emplace(start.base(), axis);
		}
	}
	if (pylons.empty() && spans.empty()) return last_error;
	cost.AddCost(_price[Price::BuildRail] * METRO_POWER_LINE_REMOVE_FACTOR * static_cast<int>(pylons.size() + spans.size()));
	if (flags.Test(DoCommandFlag::Execute)) {
		for (const auto &[start, axis] : spans) {
			MarkSpanDirty(TileIndex{start}, axis, GetSpanLength(TileIndex{start}, axis, 1, owner));
			_metro_power_lines[start] &= ~SpanBit(axis);
		}
		for (TileIndex t : pylons) RemovePylon(t);
		MetroPowerMarkDirty();
	}
	return cost;
}

/**
 * Build or remove a straight power line: pylons at most #METRO_POWER_LINE_MAX_SPAN tiles apart, the wires between them
 * pass over anything. The line rests on the pylons and spans of the company that it meets; the ends that lie on
 * buildings are left out (a grid building next to a pylon joins it).
 * @param flags Type of operation.
 * @param tile End tile.
 * @param start Start tile.
 * @param remove Remove the line instead of building it.
 * @return The cost of this operation or an error.
 */
CommandCost CmdMetroBuildPowerLine(DoCommandFlags flags, TileIndex tile, TileIndex start, bool remove)
{
	if (!Company::IsValidID(_current_company) || start >= Map::Size()) return CMD_ERROR;
	if (TileX(start) != TileX(tile) && TileY(start) != TileY(tile)) return CommandCost(STR_METRO_POWER_ERR_STRAIGHT);
	if (remove) return RemovePowerLine(flags, TileArea(start, tile));

	const uint8_t owner = _current_company.base();
	const Axis axis = TileY(start) == TileY(tile) ? Axis::X : Axis::Y;
	const int dir = start <= tile ? 1 : -1;

	/* What a pylon on each tile means; from the start of the drag, so that the pylons are counted from there. */
	static constexpr uint NO_PYLON = UINT_MAX;
	struct Place {
		TileIndex tile;
		uint price;      ///< How unwelcome a pylon is here: 0 for one that stands already, NO_PYLON if it cannot stand.
		bool stop;       ///< The line has to rest here: an own pylon, or an own span crosses the line.
		uint best = NO_PYLON; ///< Cheapest way to the end of the line from here.
		int next = 0;    ///< Tiles to the next pylon on this way.
	};
	std::vector<Place> places;
	CommandCost error(STR_ERROR_ALREADY_BUILT);
	for (int i = 0; i <= static_cast<int>(DistanceManhattan(start, tile)); i++) {
		TileIndex t = TileAlong(start, axis, i * dir);
		auto it = _metro_power_lines.find(t.base());
		if (it != _metro_power_lines.end() && LineOwner(it->second) == owner) {
			places.push_back({t, 0, true});
			continue;
		}
		CommandCost ret = it != _metro_power_lines.end() ? CommandCost(STR_METRO_POWER_ERR_NOT_OWNER) : CheckPowerLineTile(t);
		if (ret.Succeeded() && (IsMetroElevatedTile(t) || IsBridgeAbove(t))) ret = CommandCost(STR_METRO_POWER_ERR_BUILDING);
		if (ret.Failed()) {
			error = ret;
			places.push_back({t, NO_PYLON, false});
			continue;
		}
		int behind;
		places.push_back({t, IsTileType(t, TileType::Clear) || IsTileType(t, TileType::Trees) ? 10U : 25U, GetSpanAbove(t, OtherAxis(axis), owner, behind) != 0});
	}
	while (!places.empty() && places.back().price == NO_PYLON) places.pop_back();
	size_t first = 0;
	while (first < places.size() && places[first].price == NO_PYLON) first++;
	if (first == places.size()) return error;

	/* The cheapest row of pylons: few of them, rather beside roads and tracks than on them. */
	places.back().best = places.back().price;
	for (int i = static_cast<int>(places.size()) - 2; i >= static_cast<int>(first); i--) {
		Place &p = places[i];
		if (p.price == NO_PYLON) continue;
		for (int d = 1; d <= METRO_POWER_LINE_MAX_SPAN && i + d < static_cast<int>(places.size()); d++) {
			const Place &q = places[i + d];
			if (q.best != NO_PYLON && p.price + q.best <= p.best) {
				p.best = p.price + q.best;
				p.next = d;
			}
			if (q.stop) break;
		}
	}
	if (places[first].best == NO_PYLON) return CommandCost(STR_METRO_POWER_ERR_SPAN);

	/* Plan first: building changes the spans that are looked at. */
	std::vector<TileIndex> pylons;
	std::vector<std::pair<TileIndex, int>> spans; // From the pylon towards + of the axis.
	uint length = 0;
	for (size_t i = first;; i += places[i].next) {
		const Place &p = places[i];
		if (p.price != 0) pylons.push_back(p.tile);
		if (i == first && p.price != 0) length++;
		if (p.next == 0) break;
		TileIndex a = p.tile;
		TileIndex b = places[i + p.next].tile;
		if (dir < 0) std::swap(a, b);
		/* Joined already: neighbour pylons, a span between them, or parts of one span. */
		int behind;
		bool joined = p.price == 0 && places[i + p.next].price == 0 && (p.next == 1 || GetSpanLength(a, axis, 1, owner) != 0);
		if (!joined && GetSpanAbove(b, axis, owner, behind) > 0) joined = behind >= p.next;
		if (!joined && GetSpanAbove(a, axis, owner, behind) > behind) joined = GetSpanAbove(a, axis, owner, behind) - behind >= p.next;
		if (joined) continue;
		length += p.next;
		spans.emplace_back(a, p.next);
	}
	if (pylons.empty() && spans.empty()) return CommandCost(STR_ERROR_ALREADY_BUILT);

	if (flags.Test(DoCommandFlag::Execute)) {
		for (TileIndex t : pylons) AddPylon(t, owner);
		for (auto [a, span] : spans) {
			if (span < 2) continue;
			_metro_power_lines[a.base()] |= SpanBit(axis);
			MarkSpanDirty(a, axis, span);
		}
		MetroPowerMarkDirty();
	}
	return CommandCost(ExpensesType::Construction, GetMetroPowerLineCost() * std::max(length, 1U));
}

/**
 * Lines of saves before metro_power v2 have a pylon on every tile: keep every third one, the ends, the junctions and
 * the pylons next to buildings of the grid.
 */
void MetroPowerThinOutLines()
{
	const std::map<uint32_t, uint8_t> old = _metro_power_lines;
	auto is_line = [&](TileIndex t, uint8_t owner) {
		if (t == INVALID_TILE) return false;
		auto it = old.find(t.base());
		return it != old.end() && LineOwner(it->second) == owner;
	};
	std::vector<std::pair<TileIndex, uint8_t>> spans;
	for (const auto &[start, line] : old) {
		const uint8_t owner = LineOwner(line);
		for (Axis axis : {Axis::X, Axis::Y}) {
			if (is_line(TileAlong(TileIndex{start}, axis, -1), owner)) continue; // Not the start of a run.
			TileIndex kept{start};
			int since = 0;
			for (TileIndex t = TileAlong(kept, axis, 1); is_line(t, owner); t = TileAlong(t, axis, 1)) {
				since++;
				TileIndex next = TileAlong(t, axis, 1);
				bool keep = since == METRO_POWER_LINE_MAX_SPAN || !is_line(next, owner);
				for (int side : {-1, 1}) {
					TileIndex s = TileAlong(t, OtherAxis(axis), side);
					keep |= is_line(s, owner) || (s != INVALID_TILE && LineConnects(s, owner)); // The pylons beside it may be gone already.
				}
				if (!keep) {
					_metro_power_lines.erase(t.base());
					continue;
				}
				if (since > 1) spans.emplace_back(kept, SpanBit(axis));
				kept = t;
				since = 0;
			}
		}
	}
	for (auto [t, bit] : spans) _metro_power_lines[t.base()] |= bit;
	_topology_dirty = true;
}

/* ---------------------------------------------------------------------------------------------- */
/* Building the grid buildings                                                                    */
/* ---------------------------------------------------------------------------------------------- */

extern CommandCost CheckBuildableTile(TileIndex tile, DiagDirections invalid_dirs, int &allowed_z, bool allow_steep, bool check_bridge);

/**
 * Build a plant, substation or vent shaft.
 * @param flags Type of operation.
 * @param tile North tile.
 * @param building #MetroPowerBuilding to build.
 * @return The cost of this operation or an error.
 */
CommandCost CmdMetroBuildPowerObject(DoCommandFlags flags, TileIndex tile, uint8_t building)
{
	if (building >= METRO_POWER_BUILDING_COUNT || !Company::IsValidID(_current_company)) return CMD_ERROR;
	MetroPowerBuilding type = static_cast<MetroPowerBuilding>(building);
	const MetroPowerBuildingSpec &spec = GetBuildingSpec(type);
	if (!IsMetroPowerBuildingAvailable(type)) return CommandCostWithParam(STR_METRO_POWER_ERR_YEAR, spec.intro_year);
	if (!Object::CanAllocateItem()) return CommandCost(STR_ERROR_TOO_MANY_OBJECTS);

	const ObjectSpec *ospec = ObjectSpec::Get(spec.object);
	TileArea area(tile, GB(ospec->size, 0, 4), GB(ospec->size, 4, 4));
	if (TileX(tile) + area.w >= Map::MaxX() || TileY(tile) + area.h >= Map::MaxY()) return CommandCost(STR_ERROR_TOO_CLOSE_TO_EDGE_OF_MAP);

	CommandCost cost(ExpensesType::Construction, GetMetroPowerBuildingCost(type));
	if (type == MetroPowerBuilding::HydroDam) {
		DiagDirection lower;
		if (!GetDamSite(tile, lower)) return CommandCost(STR_METRO_POWER_ERR_DAM);
		if (IsBridgeAbove(tile)) return CommandCost(STR_ERROR_MUST_DEMOLISH_BRIDGE_FIRST);
		if (HasMetroPowerLine(tile)) return CommandCost(STR_METRO_POWER_ERR_LINE_IN_WAY);
		CommandCost ret = EnsureNoVehicleOnGround(tile);
		if (ret.Failed()) return ret;
		if (flags.Test(DoCommandFlag::Execute)) {
			BuildObject(spec.object, tile, _current_company, nullptr, to_underlying(lower));
			UpdatePlaceOutputs();
			MarkTileDirtyByTile(tile);
			MetroPowerMarkDirty();
		}
		return cost;
	}
	int allowed_z = -1;
	for (TileIndex t : area) {
		if (IsBridgeAbove(t)) return CommandCost(STR_ERROR_MUST_DEMOLISH_BRIDGE_FIRST);
		if (IsWaterTile(t)) return CommandCost(STR_ERROR_CAN_T_BUILD_ON_WATER);
		if (HasMetroPowerLine(t)) return CommandCost(STR_METRO_POWER_ERR_LINE_IN_WAY);
		CommandCost ret = Command<Commands::LandscapeClear>::Do(DoCommandFlags{flags}.Reset(DoCommandFlag::Execute), t);
		if (ret.Failed()) return ret;
		cost.AddCost(std::move(ret));
		ret = CheckBuildableTile(t, {}, allowed_z, false, false);
		if (ret.Failed()) return ret;
		cost.AddCost(std::move(ret));
	}

	if (flags.Test(DoCommandFlag::Execute)) {
		for (TileIndex t : area) Command<Commands::LandscapeClear>::Do(flags, t);
		BuildObject(spec.object, tile, _current_company, nullptr);
		if (spec.role == MetroPowerRole::Plant) GetObjectPlantState(Object::GetByTile(tile));
		if (IsMetroPowerPlaceDependent(type)) UpdatePlaceOutputs();
		MetroPowerMarkDirty();
	}
	return cost;
}

Money GetMetroPowerBatteryCost()
{
	return _price[Price::TownAction] * METRO_POWER_BATTERY_COST_FACTOR >> 8;
}

/** Whether the tile has a substation without a battery and batteries are known already. */
bool CanBuildMetroPowerBattery(TileIndex tile)
{
	const Object *o = GetPowerObjectAt(tile);
	return o != nullptr && GetBuilding(o) == MetroPowerBuilding::Substation && !_metro_power_batteries.contains(o->index.base()) && CalTime::CurYear().base() >= METRO_POWER_BATTERY_YEAR;
}

/**
 * Add a battery to a substation: it takes what the plants have left and gives it back in a shortage.
 * @param flags Type of operation.
 * @param tile Tile of the substation.
 * @return The cost of this operation or an error.
 */
CommandCost CmdMetroBuildPowerBattery(DoCommandFlags flags, TileIndex tile)
{
	if (!Company::IsValidID(_current_company) || tile >= Map::Size()) return CMD_ERROR;
	const Object *o = GetPowerObjectAt(tile);
	if (o == nullptr || GetBuilding(o) != MetroPowerBuilding::Substation) return CMD_ERROR;
	CommandCost ret = CheckTileOwnership(tile);
	if (ret.Failed()) return ret;
	if (CalTime::CurYear().base() < METRO_POWER_BATTERY_YEAR) return CommandCostWithParam(STR_METRO_POWER_ERR_YEAR, METRO_POWER_BATTERY_YEAR);
	if (_metro_power_batteries.contains(o->index.base())) return CommandCost(STR_ERROR_ALREADY_BUILT);
	if (flags.Test(DoCommandFlag::Execute)) {
		_metro_power_batteries[o->index.base()] = 0;
		MarkTileDirtyByTile(tile);
		InvalidateWindowClassesData(WindowClass::MetroPowerNetwork);
	}
	return CommandCost(ExpensesType::Construction, GetMetroPowerBatteryCost());
}

/** Set the blackout priority of the company. */
CommandCost CmdMetroSetPowerPriority(DoCommandFlags flags, bool tracks_first)
{
	if (!Company::IsValidID(_current_company)) return CMD_ERROR;
	if (flags.Test(DoCommandFlag::Execute)) {
		MetroPowerCompanyState &state = _metro_power_companies[_current_company.base()];
		state.company = _current_company.base();
		state.tracks_first = tracks_first;
		MetroPowerMarkDirty();
		InvalidateWindowClassesData(WindowClass::MetroPowerNetwork);
	}
	return CommandCost();
}

static bool IsTracksFirst(CompanyID company)
{
	auto it = _metro_power_companies.find(company.base());
	return it != _metro_power_companies.end() && it->second.tracks_first;
}

void MetroPowerOnObjectRemoved(uint32_t object)
{
	std::erase_if(_metro_power_plants, [object](const MetroPowerPlantState &state) { return state.kind == 0 && state.id == object; });
	_metro_power_batteries.erase(object);
	MetroPowerMarkDirty();
}

/* ---------------------------------------------------------------------------------------------- */
/* Networks                                                                                       */
/* ---------------------------------------------------------------------------------------------- */

void MetroPowerMarkDirty()
{
	_topology_dirty = true;
}

/** The lines of a company go to the one that has bought it, or away. */
void MetroPowerChangeOwner(Owner old_owner, Owner new_owner)
{
	MetroPowerMarkDirty();
	_metro_power_companies.erase(old_owner.base());
	for (auto it = _metro_power_lines.begin(); it != _metro_power_lines.end();) {
		if (LineOwner(it->second) != old_owner.base()) {
			++it;
		} else if (new_owner == INVALID_OWNER) {
			MarkTileDirtyByTile(TileIndex{it->first});
			it = _metro_power_lines.erase(it);
		} else {
			it->second = static_cast<uint8_t>((it->second & ~METRO_POWER_LINE_OWNER_MASK) | new_owner.base());
			++it;
		}
	}
}

/** Find the networks: flood fill over the lines, grid buildings and power stations touching each other. */
static void RebuildNetworks()
{
	_topology_dirty = false;
	_networks.clear();
	_object_network.clear();
	_line_network.clear();
	_industry_networks.clear();

	/* Tiles of the vanilla power stations, shared by all companies. */
	std::unordered_map<uint32_t, uint32_t> station_tiles; // tile -> industry
	for (const Industry *i : Industry::Iterate()) {
		if (!IsMetroPowerStationIndustry(i)) continue;
		for (TileIndex t : i->location) {
			if (IsTileType(t, TileType::Industry) && GetIndustryIndex(t) == i->index) station_tiles[t.base()] = i->index.base();
		}
	}

	for (const Company *c : Company::Iterate()) {
		std::unordered_map<uint32_t, uint32_t> object_tiles; // tile -> object
		for (const Object *o : Object::Iterate()) {
			if (!IsMetroPowerObject(o->type) || GetTileOwner(o->location.tile) != c->index) continue;
			for (TileIndex t : o->location) object_tiles[t.base()] = o->index.base();
		}
		std::vector<uint32_t> starts;
		for (const auto &[tile, owner] : _metro_power_lines) {
			if (LineOwner(owner) == c->index.base()) starts.push_back(tile);
		}
		for (const auto &[tile, object] : object_tiles) starts.push_back(tile);
		std::sort(starts.begin(), starts.end());

		auto is_node = [&](uint32_t t) {
			if (object_tiles.contains(t) || station_tiles.contains(t)) return true;
			auto it = _metro_power_lines.find(t);
			return it != _metro_power_lines.end() && LineOwner(it->second) == c->index.base();
		};

		std::unordered_set<uint32_t> visited;
		for (uint32_t start : starts) {
			if (visited.contains(start)) continue;
			PowerNetwork net;
			net.owner = c->index;
			std::unordered_set<uint32_t> objects;
			std::unordered_set<uint32_t> industries;
			std::vector<uint32_t> lines;
			std::vector<uint32_t> stack{start};
			visited.insert(start);
			while (!stack.empty()) {
				uint32_t t = stack.back();
				stack.pop_back();
				if (auto it = object_tiles.find(t); it != object_tiles.end()) {
					objects.insert(it->second);
				} else if (auto st = station_tiles.find(t); st != station_tiles.end()) {
					industries.insert(st->second);
				} else {
					net.line_tiles += GetLineLength(TileIndex{t}, c->index.base());
					lines.push_back(t);
					for (Axis axis : {Axis::X, Axis::Y}) {
						for (int dir : {-1, 1}) {
							int span = GetSpanLength(TileIndex{t}, axis, dir, c->index.base());
							if (span == 0) continue;
							uint32_t end = TileAlong(TileIndex{t}, axis, span * dir).base();
							if (visited.insert(end).second) stack.push_back(end);
						}
					}
				}
				TileIndex tile{t};
				for (DiagDirection dir : EnumRange(DiagDirection::End)) {
					TileIndex next = TileAddByDiagDir(tile, dir);
					if (!IsValidTile(next) || visited.contains(next.base()) || !is_node(next.base())) continue;
					visited.insert(next.base());
					stack.push_back(next.base());
				}
			}
			if (objects.empty() && industries.empty()) continue;

			int index = static_cast<int>(_networks.size());
			for (uint32_t line : lines) _line_network[line] = index;
			for (uint32_t object : objects) {
				_object_network[object] = index;
				switch (GetBuildingSpec(GetBuilding(Object::Get(object))).role) {
					case MetroPowerRole::Plant: net.plants.push_back(object); break;
					case MetroPowerRole::Substation: net.substations.push_back(object); break;
					case MetroPowerRole::Vent: net.vents.push_back(object); break;
				}
			}
			net.industries.assign(industries.begin(), industries.end());
			std::sort(net.plants.begin(), net.plants.end());
			std::sort(net.substations.begin(), net.substations.end());
			std::sort(net.vents.begin(), net.vents.end());
			std::sort(net.industries.begin(), net.industries.end());
			for (uint32_t ind : net.industries) _industry_networks[ind]++;
			_networks.push_back(std::move(net));
		}
	}
	InvalidateWindowClassesData(WindowClass::MetroPowerNetwork);
}

/** Whether trains of the rail type take their power from the grid: it has wires, or it is a maglev. */
bool MetroPowerRailTypeNeedsGrid(RailType railtype)
{
	const RailTypeInfo *rti = GetRailTypeInfo(railtype);
	return rti->flags.Test(RailTypeFlag::Catenary) || (_settings_game.vehicle.metro_maglev_needs_grid && rti->acceleration_type == VehicleAccelerationModel::Maglev);
}

/** Whether the road vehicle is a tram that takes its power from the wires; the steam and diesel trams of NewGRFs do not. */
static bool TramNeedsGrid(const RoadVehicle *v)
{
	if (!_settings_game.vehicle.metro_trams_need_grid || !RoadTypeIsTram(v->roadtype) || !GetRoadTypeInfo(v->roadtype)->flags.Test(RoadTypeFlag::Catenary)) return false;
	const uint8_t effect = RoadVehInfo(v->engine_type)->visual_effect;
	if (effect == VE_DEFAULT || HasBit(effect, VE_DISABLE_EFFECT)) return true;
	const uint type = GB(effect, VE_TYPE_START, VE_TYPE_COUNT);
	return type != VE_TYPE_STEAM && type != VE_TYPE_DIESEL;
}

/** Engine power of a tram in hp; the property is in units of 10 hp. */
static uint32_t GetTramPower(const RoadVehicle *v)
{
	return std::max<uint32_t>(RoadVehInfo(v->engine_type)->power * 10, METRO_POWER_TRAM_MIN_HP);
}

/** Owner of the tram track with wires on the tile, INVALID_OWNER when there is none or trams need no grid. */
Owner MetroPowerGetTramTrackOwner(TileIndex tile)
{
	if (!_settings_game.vehicle.metro_trams_need_grid || !_settings_game.vehicle.metro_trains_need_grid) return INVALID_OWNER;
	if (!IsTileType(tile, TileType::Road) && !IsAnyRoadStopTile(tile)) return INVALID_OWNER;
	const RoadType type = GetRoadTypeTram(tile);
	if (type == INVALID_ROADTYPE || !GetRoadTypeInfo(type)->flags.Test(RoadTypeFlag::Catenary)) return INVALID_OWNER;
	return IsRoadDepotTile(tile) ? GetTileOwner(tile) : GetRoadOwner(tile, RoadTramType::Tram);
}

/** Whether the engine part takes its power from the grid: all its rail types do. */
static bool NeedsGrid(const Train *u)
{
	if (u->railtypes.None()) return false;
	for (RailType rt : u->railtypes) {
		if (!MetroPowerRailTypeNeedsGrid(rt)) return false;
	}
	return true;
}

/** Power of a part of a train in hp, as Train::GetPower and GetPoweredPartPower without the track check. */
static uint32_t GetPartPower(const Train *u)
{
	uint32_t hp = 0;
	if (!u->IsArticulatedPart()) {
		hp = RailVehInfo(u->engine_type)->power;
		if (u->IsMultiheaded()) hp /= 2;
	}
	if (u->flags.Test(VehicleRailFlag::PoweredWagon)) hp += RailVehInfo(u->gcache.first_engine)->pow_wag_power;
	return hp;
}

/** What a part of a train takes from the grid at full power. */
static uint32_t GetPartKw(const Train *u, uint32_t hp)
{
	const uint32_t kw = hp * METRO_POWER_HP_TO_KW_PERMILLE / 1000;
	return u->GetAccelerationType() == VehicleAccelerationModel::Maglev ? kw / METRO_POWER_MAGLEV_DIVISOR : kw;
}

/** Nearest substation of the list covering the tile, or UINT32_MAX. */
static uint32_t FindCoveringSubstation(const SubstationList &list, TileIndex tile)
{
	uint32_t best = UINT32_MAX;
	uint best_dist = UINT_MAX;
	for (const auto &[object, sub_tile] : list) {
		uint dx = Delta(TileX(sub_tile), TileX(tile));
		uint dy = Delta(TileY(sub_tile), TileY(tile));
		if (dx > METRO_POWER_SUBSTATION_RADIUS || dy > METRO_POWER_SUBSTATION_RADIUS) continue;
		if (dx + dy < best_dist) {
			best_dist = dx + dy;
			best = object;
		}
	}
	return best;
}

/** Key of a piece of track in #_track_sections; the rails of the metro lie under tiles without rails of the surface. */
static uint64_t TrackKey(TileIndex tile, bool tram)
{
	return static_cast<uint64_t>(tile.base()) << 1 | (tram ? 1 : 0);
}

/** The sides of a tile that the track pieces reach. */
static DiagDirections GetSidesOfTracks(TrackBits bits)
{
	DiagDirections sides{};
	for (DiagDirection side : EnumRange(DiagDirection::End)) {
		if ((bits & DiagdirReachesTracks(ReverseDiagDir(side))) != TRACK_BIT_NONE) sides.Set(side);
	}
	return sides;
}

/**
 * The sides over which the current goes on from the tile: wires, the maglev, or the metro on layer -1.
 * @param tile the tile
 * @param tram tram track, else rails
 * @param[out] far the other end of a bridge or tunnel that starts here, else INVALID_TILE
 */
static DiagDirections GetPowerSides(TileIndex tile, bool tram, TileIndex &far)
{
	far = INVALID_TILE;
	DiagDirections sides{};
	if (tram) {
		if (!MayHaveRoad(tile)) return sides;
		const RoadType type = GetRoadTypeTram(tile);
		if (type == INVALID_ROADTYPE || !GetRoadTypeInfo(type)->flags.Test(RoadTypeFlag::Catenary)) return sides;
		const RoadBits bits = GetAnyRoadBits(tile, RoadTramType::Tram, true);
		for (DiagDirection side : EnumRange(DiagDirection::End)) {
			if ((bits & DiagDirToRoadBits(side)).Any()) sides.Set(side);
		}
	} else if (IsMetroOverlayTile(tile)) {
		const MetroUndergroundTile *ut = GetMetroUndergroundTile(tile, 1); // Electric trains go no deeper.
		if (ut == nullptr) return sides;
		if (ut->depot >= 1 && ut->depot <= 4) {
			sides.Set(static_cast<DiagDirection>(ut->depot - 1));
			return sides;
		}
		return GetSidesOfTracks(static_cast<TrackBits>(ut->tracks));
	} else {
		TrackBits bits = TRACK_BIT_NONE;
		switch (GetTileType(tile)) {
			case TileType::Railway:
				if (IsRailDepot(tile)) {
					if (MetroPowerRailTypeNeedsGrid(GetRailType(tile))) sides.Set(GetRailDepotDirection(tile));
					return sides;
				}
				bits = GetTrackBits(tile);
				break;
			case TileType::Road:
				if (IsLevelCrossing(tile)) bits = GetCrossingRailBits(tile);
				break;
			case TileType::Station:
				if (HasStationTileRail(tile)) bits = GetRailStationTrackBits(tile);
				break;
			case TileType::TunnelBridge:
				if (GetTunnelBridgeTransportType(tile) == TransportType::Rail) bits = GetTunnelBridgeTrackBits(tile);
				break;
			default: break;
		}
		if (bits == TRACK_BIT_NONE) return sides;
		const DiagDirections reached = GetSidesOfTracks(bits);
		for (DiagDirection side : EnumRange(DiagDirection::End)) {
			if (!reached.Test(side)) continue;
			const RailType type = GetTileRailTypeByEntryDir(tile, ReverseDiagDir(side));
			if (type != INVALID_RAILTYPE && MetroPowerRailTypeNeedsGrid(type)) sides.Set(side);
		}
	}
	if (IsTileType(tile, TileType::TunnelBridge)) {
		const DiagDirection across = GetTunnelBridgeDirection(tile);
		if (sides.Test(across)) far = GetOtherTunnelBridgeEnd(tile);
		sides.Reset(across);
	}
	return sides;
}

/** Whether the current passes between the rails of two neighbour tiles; @p dir from the first to the second. */
static bool RailsJoin(TileIndex tile, TileIndex next, DiagDirection dir)
{
	const bool under = IsMetroOverlayTile(tile);
	if (under != IsMetroOverlayTile(next)) {
		/* Only a transformer joins the metro with the surface. */
		DiagDirection out;
		return under ? GetMetroTransformerDir(tile, out) && out == dir : GetMetroTransformerDir(next, out) && out == ReverseDiagDir(dir);
	}
	if (under) return true;
	const RailType a = GetTileRailTypeByEntryDir(tile, ReverseDiagDir(dir));
	const RailType b = GetTileRailTypeByEntryDir(next, dir);
	return a == b || IsCompatibleRail(a, b) || IsCompatibleRail(b, a);
}

/**
 * Find the track that is joined with track near a substation. Done at every update instead of being told of every change
 * of the tracks: all computers of a network game then always know the same.
 */
static void FindTrackSections()
{
	_track_sections.clear();
	_section_substations.clear();
	std::vector<TileIndex> stack;
	TileIndex far;
	for (const auto &[company, list] : _company_substations) {
		for (const auto &sub : list) {
			for (TileIndex t : GetTilesAround(sub.second, METRO_POWER_SUBSTATION_RADIUS)) {
				if (!IsValidTile(t)) continue;
				for (bool tram : {false, true}) {
					auto it = _track_sections.find(TrackKey(t, tram));
					if (it == _track_sections.end()) {
						if (GetPowerSides(t, tram, far).None() && far == INVALID_TILE) continue;
						const uint32_t section = static_cast<uint32_t>(_section_substations.size());
						_section_substations.emplace_back();
						it = _track_sections.emplace(TrackKey(t, tram), section).first;
						stack.push_back(t);
						while (!stack.empty()) {
							const TileIndex tile = stack.back();
							stack.pop_back();
							const DiagDirections sides = GetPowerSides(tile, tram, far);
							if (far != INVALID_TILE && _track_sections.emplace(TrackKey(far, tram), section).second) stack.push_back(far);
							for (DiagDirection dir : EnumRange(DiagDirection::End)) {
								if (!sides.Test(dir)) continue;
								const TileIndex next = TileAddByDiagDir(tile, dir);
								if (!IsValidTile(next) || _track_sections.contains(TrackKey(next, tram))) continue;
								TileIndex unused;
								if (!GetPowerSides(next, tram, unused).Test(ReverseDiagDir(dir)) || (!tram && !RailsJoin(tile, next, dir))) continue;
								_track_sections.emplace(TrackKey(next, tram), section);
								stack.push_back(next);
							}
						}
						it = _track_sections.find(TrackKey(t, tram)); // The table may have grown.
					}
					SubstationList &at = _section_substations[it->second][company];
					if (at.empty() || at.back() != sub) at.push_back(sub);
				}
			}
		}
	}
}

/** The substation of the company that feeds the track: the nearest one at this section, one with power if there is any. UINT32_MAX for none. */
static uint32_t FindTrackSubstation(uint8_t company, TileIndex tile, bool tram)
{
	auto section = _track_sections.find(TrackKey(tile, tram));
	if (section == _track_sections.end()) {
		/* An electric train on other track, such as the deeper metro. */
		auto it = _company_substations.find(company);
		return it == _company_substations.end() ? UINT32_MAX : FindCoveringSubstation(it->second, tile);
	}
	const auto &companies = _section_substations[section->second];
	auto list = companies.find(company);
	if (list == companies.end()) return UINT32_MAX;
	uint32_t best = UINT32_MAX;
	std::pair<bool, uint> best_rank{true, UINT_MAX};
	for (const auto &[object, sub_tile] : list->second) {
		auto it = _substations.find(object);
		const std::pair<bool, uint> rank{it == _substations.end() || !it->second.live, DistanceManhattan(sub_tile, tile)};
		if (best != UINT32_MAX && rank >= best_rank) continue;
		best_rank = rank;
		best = object;
	}
	return best;
}

/** Whether the rails or the tram track of the owner on the tile are under voltage, for the map modes. */
bool MetroPowerIsTrackFed(TileIndex tile, Owner owner, bool tram)
{
	auto it = _substations.find(FindTrackSubstation(owner.base(), tile, tram));
	return it != _substations.end() && it->second.powered;
}

/** Whether the electric trains of the company need the grid. */
static bool CompanyTrainsNeedGrid(CompanyID company)
{
	return _settings_game.vehicle.metro_trains_need_grid && Company::IsValidHumanID(company);
}

/** One powered part of a train, for the second pass. */
struct TrainPart {
	uint32_t substation; ///< Substation feeding the part, UINT32_MAX for none.
	uint32_t hp;
};

/** How a substation looks: 0 under voltage, 1 not enough power, 2 no power. */
static uint GetSubstationLook(const SubstationState &state)
{
	return !state.powered ? 2 : (state.percent < 100 ? 1 : 0);
}

/** "No power" over the trains and trams of the player that stand without traction. */
static void UpdateTrainSigns()
{
	auto needs_sign = [](const Vehicle *t) {
		return t != nullptr && t->IsPrimaryVehicle() && t->owner == _local_company && t->cur_speed == 0 && MetroPowerGetTrainPowerPercent(t) == 0 && !t->current_order.IsType(OT_LOADING) &&
				!t->vehstatus.Any({VehState::Stopped, VehState::Crashed, VehState::Hidden}) && !t->IsChainInDepot();
	};
	for (auto it = _train_signs.begin(); it != _train_signs.end();) {
		const Vehicle *t = Vehicle::GetIfValid(it->first);
		if (needs_sign(t) && t->x_pos == it->second.x && t->y_pos == it->second.y) {
			++it;
			continue;
		}
		RemoveTextEffect(it->second.effect);
		it = _train_signs.erase(it);
	}
	for (const auto &[train, percent] : _train_power_percent) {
		if (percent != 0 || _train_signs.contains(train)) continue;
		const Vehicle *t = Vehicle::GetIfValid(train);
		if (needs_sign(t)) _train_signs[train] = {ShowFillingPercent(t->x_pos, t->y_pos, t->z_pos + 26, 0, STR_METRO_POWER_SIGN_NO_POWER), t->x_pos, t->y_pos};
	}
}

/** The same share of the demand for all tracks of a network; when it is too small, whole substations are cut off. */
static void FeedTracks(PowerNetwork &net, uint32_t supply, uint32_t &avail)
{
	uint64_t demand = 0;
	for (uint32_t object : net.substations) demand += _substations[object].demand_kw;
	net.track_demand_kw = static_cast<uint32_t>(demand);
	net.track_percent = supply > 0 ? 100 : 0;
	const bool shortage = demand > avail;
	uint64_t fed = 0;
	for (uint32_t object : net.substations) {
		SubstationState &state = _substations[object];
		state.powered = supply > 0 && (!shortage || state.demand_kw == 0 || (fed + state.demand_kw) * METRO_POWER_MIN_SHARE <= static_cast<uint64_t>(avail) * 100);
		if (state.powered) fed += state.demand_kw;
	}
	if (shortage && fed > avail) net.track_percent = static_cast<uint>(static_cast<uint64_t>(avail) * 100 / fed);
	for (uint32_t object : net.substations) {
		SubstationState &state = _substations[object];
		state.percent = state.powered ? static_cast<uint8_t>(net.track_percent) : 0;
	}
	avail -= static_cast<uint32_t>(std::min<uint64_t>(fed * net.track_percent / 100, avail));
}

/** Power a battery can give until the next update. */
static uint32_t GetBatteryKw(uint32_t charge)
{
	const uint32_t kw = std::min(METRO_POWER_BATTERY_KW, charge / METRO_POWER_UPDATE_TICKS);
	return kw < METRO_POWER_BATTERY_MIN_KW ? 0 : kw; // The last drops feed nobody, but would keep the substation alight.
}

/**
 * Update supply, demand, blackouts and the power of the electric trains.
 * @param elapsed Ticks since the last update, for the charge of the batteries; 0 when nothing of the game may change.
 */
static void UpdatePower(uint elapsed = 0)
{
	if (_topology_dirty) RebuildNetworks();

	/* Substations of each company. */
	std::map<uint8_t, SubstationList> &company_substations = _company_substations;
	company_substations.clear();
	std::unordered_map<uint32_t, SubstationState> old_substations;
	old_substations.swap(_substations);
	for (size_t n = 0; n < _networks.size(); n++) {
		for (uint32_t object : _networks[n].substations) {
			const Object *o = Object::Get(object);
			company_substations[_networks[n].owner.base()].emplace_back(object, o->location.tile);
			_substations[object].network = static_cast<int>(n);
		}
	}
	/* Substations without any network (no line, no plant) still cover tiles, but have no power. */
	for (const Object *o : Object::Iterate()) {
		if (!IsMetroPowerObject(o->type) || GetBuildingSpec(GetBuilding(o)).role != MetroPowerRole::Substation) continue;
		if (_substations.contains(o->index.base())) continue;
		company_substations[GetTileOwner(o->location.tile).base()].emplace_back(o->index.base(), o->location.tile);
		_substations[o->index.base()].network = -1;
	}
	for (auto &[company, list] : company_substations) std::sort(list.begin(), list.end());

	/* Capacity of each network. */
	for (PowerNetwork &net : _networks) {
		net.capacity_kw = 0;
		net.nominal_kw = 0;
		net.vent_demand_kw = 0;
		net.track_demand_kw = 0;
		net.supplied_kw = 0;
		net.peak_kw = 0;
		net.battery_kw = 0;
		net.fed_vents.clear();
		for (uint32_t object : net.plants) {
			const MetroPowerPlantState &state = GetObjectPlantState(Object::Get(object));
			net.capacity_kw += GetPlantCapacityKw(state);
			net.nominal_kw += GetPlantNominalKw(state);
		}
		for (uint32_t ind : net.industries) {
			const MetroPowerPlantState &state = GetIndustryPlantState(Industry::Get(ind));
			uint share = std::max<uint>(_industry_networks[ind], 1);
			net.capacity_kw += GetPlantCapacityKw(state) / share;
			net.nominal_kw += GetPlantNominalKw(state) / share;
		}
		uint32_t supply = net.capacity_kw;
		for (uint32_t object : net.substations) {
			if (auto it = _metro_power_batteries.find(object); it != _metro_power_batteries.end()) supply += GetBatteryKw(it->second);
		}
		for (uint32_t object : net.substations) _substations[object].live = supply > 0;
	}
	FindTrackSections();

	/* Vent shafts take power from the nearest covering substation. */
	_vents.clear();
	for (const Object *o : Object::Iterate()) {
		if (!IsMetroPowerObject(o->type) || GetBuildingSpec(GetBuilding(o)).role != MetroPowerRole::Vent) continue;
		VentState &vent = _vents[o->index.base()];
		auto it = company_substations.find(GetTileOwner(o->location.tile).base());
		if (it == company_substations.end()) continue;
		uint32_t sub = FindCoveringSubstation(it->second, o->location.tile);
		if (sub == UINT32_MAX) continue;
		vent.network = _substations[sub].network;
		if (vent.network >= 0) _networks[vent.network].fed_vents.push_back(o->index.base());
	}

	/* Demand of the electric trains and trams. */
	std::vector<std::pair<const Vehicle *, std::vector<TrainPart>>> trains;
	std::vector<std::pair<const Vehicle *, uint32_t>> free_power; // power of parts that do not need the grid
	for (const Train *front : Train::Iterate()) {
		if (!front->IsFrontEngine() || !CompanyTrainsNeedGrid(front->owner) || front->vehstatus.Test(VehState::Crashed)) continue;
		bool idle = front->vehstatus.Test(VehState::Stopped) || front->IsChainInDepot() || front->current_order.IsType(OT_LOADING) ||
				front->flags.Test(VehicleRailFlag::BreakdownStopped);
		std::vector<TrainPart> parts;
		uint32_t free = 0;
		for (const Train *u = front; u != nullptr; u = u->Next()) {
			uint32_t hp = GetPartPower(u);
			if (hp == 0) continue;
			if (!NeedsGrid(u)) {
				free += hp;
				continue;
			}
			uint32_t sub = FindTrackSubstation(front->owner.base(), u->tile, false);
			parts.push_back({sub, hp});
			if (sub != UINT32_MAX) {
				SubstationState &state = _substations[sub];
				if (!idle) state.demand_kw += GetPartKw(u, hp);
				if (!front->vehstatus.Test(VehState::Stopped) && !front->IsChainInDepot()) state.peak_kw += GetPartKw(u, hp);
			}
		}
		if (parts.empty()) continue;
		trains.emplace_back(front, std::move(parts));
		free_power.emplace_back(front, free);
	}
	for (const RoadVehicle *tram : RoadVehicle::Iterate()) {
		if (!tram->IsFrontEngine() || !CompanyTrainsNeedGrid(tram->owner) || tram->vehstatus.Test(VehState::Crashed) || !TramNeedsGrid(tram)) continue;
		const uint32_t hp = GetTramPower(tram);
		const uint32_t kw = hp * METRO_POWER_HP_TO_KW_PERMILLE / 1000;
		const uint32_t sub = FindTrackSubstation(tram->owner.base(), tram->tile, true);
		if (sub != UINT32_MAX && !tram->vehstatus.Test(VehState::Stopped) && !tram->IsChainInDepot()) {
			SubstationState &state = _substations[sub];
			state.peak_kw += kw;
			if (!tram->current_order.IsType(OT_LOADING) && tram->breakdown_ctr != 1) state.demand_kw += kw;
		}
		trains.emplace_back(tram, std::vector<TrainPart>{{sub, hp}});
		free_power.emplace_back(tram, 0);
	}

	/* Feed the consumers of each network by priority. A power station may feed several networks, or none any more. */
	for (MetroPowerPlantState &state : _metro_power_plants) state.used_kw = 0;
	uint32_t year = CalTime::CurYear().base();
	for (size_t n = 0; n < _networks.size(); n++) {
		PowerNetwork &net = _networks[n];
		uint32_t supply = net.capacity_kw;
		for (uint32_t object : net.substations) {
			if (auto it = _metro_power_batteries.find(object); it != _metro_power_batteries.end()) supply += GetBatteryKw(it->second);
		}
		uint32_t avail = supply;
		auto feed_vents = [&]() {
			for (uint32_t object : net.fed_vents) {
				uint32_t kw = GetBuildingSpec(MetroPowerBuilding::VentShaft).power_kw;
				net.vent_demand_kw += kw;
				VentState &vent = _vents[object];
				vent.grid = avail >= kw;
				if (vent.grid) avail -= kw;
			}
		};
		if (IsTracksFirst(net.owner)) {
			FeedTracks(net, supply, avail);
			feed_vents();
		} else {
			feed_vents();
			FeedTracks(net, supply, avail);
		}
		net.supplied_kw = supply - avail;
		net.peak_kw = net.vent_demand_kw;
		for (uint32_t object : net.substations) net.peak_kw += _substations[object].peak_kw;

		/* The batteries give what the plants cannot, and take what they have left. */
		uint32_t plants_kw = std::min(net.supplied_kw, net.capacity_kw);
		net.battery_kw = net.supplied_kw - plants_kw;
		uint32_t give = net.battery_kw;
		uint32_t left = net.capacity_kw - plants_kw;
		for (uint32_t object : net.substations) {
			auto it = _metro_power_batteries.find(object);
			if (it == _metro_power_batteries.end()) continue;
			uint32_t &charge = it->second;
			const uint32_t out = std::min(give, GetBatteryKw(charge));
			give -= out;
			const uint32_t in = out > 0 ? 0 : std::min({left, METRO_POWER_BATTERY_CHARGE_KW, (METRO_POWER_BATTERY_MAX - std::min(charge, METRO_POWER_BATTERY_MAX)) / METRO_POWER_UPDATE_TICKS});
			left -= in;
			plants_kw += in;
			charge = charge + in * elapsed - std::min(out * elapsed, charge);
		}

		/* The load of the plants decides the fuel they burn. */
		auto set_used = [&](MetroPowerPlantState &state, uint32_t capacity) {
			state.used_kw += net.capacity_kw == 0 ? 0 : static_cast<uint32_t>(static_cast<uint64_t>(plants_kw) * capacity / net.capacity_kw);
		};
		for (uint32_t object : net.plants) {
			MetroPowerPlantState &state = GetObjectPlantState(Object::Get(object));
			set_used(state, GetPlantCapacityKw(state));
		}
		for (uint32_t ind : net.industries) {
			MetroPowerPlantState &state = GetIndustryPlantState(Industry::Get(ind));
			set_used(state, GetPlantCapacityKw(state) / std::max<uint>(_industry_networks[ind], 1));
		}
	}
	for (auto &[object, vent] : _vents) vent.diesel = !vent.grid && year >= static_cast<uint32_t>(METRO_POWER_DIESEL_YEAR);

	/* Power of the trains. */
	std::unordered_map<uint32_t, uint8_t> old_percent;
	old_percent.swap(_train_power_percent);
	for (size_t i = 0; i < trains.size(); i++) {
		const Vehicle *front = trains[i].first;
		uint32_t total = free_power[i].second;
		uint64_t powered = static_cast<uint64_t>(free_power[i].second) * 100;
		bool any_off = false;
		std::vector<uint32_t> counted;
		for (const TrainPart &part : trains[i].second) {
			total += part.hp;
			const uint share = part.substation == UINT32_MAX ? 0 : _substations[part.substation].percent;
			const bool on = share > 0;
			powered += static_cast<uint64_t>(part.hp) * share;
			any_off |= share < 100;
			if (part.substation != UINT32_MAX && std::ranges::find(counted, part.substation) == counted.end()) {
				counted.push_back(part.substation);
				SubstationState &state = _substations[part.substation];
				state.trains++;
				if (!on) state.trains_unpowered++;
			}
		}
		if (!any_off || total == 0) {
			_train_stop_news.erase(front->index.base());
			continue;
		}
		uint8_t percent = static_cast<uint8_t>(powered / total);
		if (percent == 0 && powered > 0) percent = 1;
		_train_power_percent[front->index.base()] = percent;
		if (old_percent.find(front->index.base()) == old_percent.end() || old_percent[front->index.base()] != percent) {
			SetWindowDirty(WindowClass::VehicleView, front->index);
		}

		/* News when a train without any power has come to a stop. */
		if (percent == 0 && front->cur_speed == 0 && front->owner == _local_company && !_train_stop_news.contains(front->index.base()) &&
				!front->current_order.IsType(OT_LOADING) && !front->vehstatus.Test(VehState::Stopped) && !front->IsChainInDepot()) {
			_train_stop_news.insert(front->index.base());
			AddVehicleAdviceNewsItem(front->type == VehicleType::Train ? AdviceType::TrainStuck : AdviceType::VehicleWaiting, GetEncodedString(STR_METRO_POWER_NEWS_TRAIN_STOPPED, front->index), front->index);
		}
	}
	for (const auto &[train, percent] : old_percent) {
		if (!_train_power_percent.contains(train)) SetWindowDirty(WindowClass::VehicleView, VehicleID{train});
	}

	/* Blackout news: a substation with demand is cut off although the network has plants. */
	std::map<uint8_t, TileIndex> blackout;
	for (const auto &[object, state] : _substations) {
		if (state.network < 0 || state.powered || state.demand_kw == 0 || _networks[state.network].nominal_kw == 0) continue;
		uint8_t owner = _networks[state.network].owner.base();
		TileIndex tile = Object::Get(object)->location.tile;
		if (!blackout.contains(owner) || tile < blackout[owner]) blackout[owner] = tile;
	}
	for (const auto &[company, tile] : blackout) {
		if (!_company_blackout.contains(company) && CompanyID{company} == _local_company) {
			AddTileNewsItem(GetEncodedString(STR_METRO_POWER_NEWS_BLACKOUT), NewsType::Advice, tile);
		}
	}
	for (const auto &[company, tile] : _company_blackout) {
		if (!blackout.contains(company) && CompanyID{company} == _local_company && IsValidTile(tile)) {
			AddTileNewsItem(GetEncodedString(STR_METRO_POWER_NEWS_BLACKOUT_OVER), NewsType::Advice, tile);
		}
	}
	_company_blackout.swap(blackout);

	/* Shortage: the trains are slower. Trains come and go, so it is not reported again for a while. */
	for (const PowerNetwork &net : _networks) {
		if (net.owner != _local_company || net.track_percent >= 100 || net.track_percent == 0 || net.substations.empty() || _company_blackout.contains(net.owner.base())) continue;
		if (elapsed == 0 || (_shortage_news_tick != 0 && _tick_counter - _shortage_news_tick < 90 * DAY_TICKS)) break;
		_shortage_news_tick = std::max<uint64_t>(_tick_counter, 1);
		AddTileNewsItem(GetEncodedString(STR_METRO_POWER_NEWS_SHORTAGE, net.track_percent), NewsType::Advice, Object::Get(net.substations.front())->location.tile);
		break;
	}

	/* What the player sees. */
	bool tracks_changed = _substations.size() != old_substations.size();
	for (const auto &[object, state] : _substations) {
		auto old = old_substations.find(object);
		if (old == old_substations.end() || GetSubstationLook(old->second) != GetSubstationLook(state)) MarkTileDirtyByTile(Object::Get(object)->location.tile);
		tracks_changed |= old == old_substations.end() || old->second.powered != state.powered;
	}
	if (tracks_changed) MarkWholeScreenDirty(); // The dark tracks may be anywhere.
	if (elapsed > 0 && !IsHeadless()) UpdateTrainSigns();

	SetWindowClassesDirty(WindowClass::MetroPowerNetwork);
}

/** Load of a network in percent of what its plants give now (999 = demand without any power). */
static uint16_t GetNetworkLoadPercent(int network)
{
	if (network < 0 || network >= static_cast<int>(_networks.size())) return 0;
	const PowerNetwork &net = _networks[network];
	uint64_t demand = static_cast<uint64_t>(net.vent_demand_kw) + net.track_demand_kw;
	if (net.capacity_kw == 0) return demand == 0 ? 0 : 999;
	return static_cast<uint16_t>(std::min<uint64_t>(demand * 100 / net.capacity_kw, 999));
}

/** The grid for the map modes: every line tile and building with its state and the load of its network. */
std::vector<MetroPowerMapItem> MetroPowerGetMapItems()
{
	if (_topology_dirty) RebuildNetworks();
	std::vector<MetroPowerMapItem> items;
	for (const auto &[tile, owner] : _metro_power_lines) {
		auto it = _line_network.find(tile);
		uint16_t load = GetNetworkLoadPercent(it == _line_network.end() ? -1 : it->second);
		items.push_back({TileIndex{tile}, Owner{LineOwner(owner)}, MetroPowerMapKind::Line, 1, load});
		for (Axis axis : {Axis::X, Axis::Y}) {
			for (int d = GetSpanLength(TileIndex{tile}, axis, 1, LineOwner(owner)) - 1; d > 0; d--) items.push_back({TileAlong(TileIndex{tile}, axis, d), Owner{LineOwner(owner)}, MetroPowerMapKind::Line, 1, load});
		}
	}
	for (const Object *o : Object::Iterate()) {
		if (!IsMetroPowerObject(o->type)) continue;
		auto net = _object_network.find(o->index.base());
		uint16_t load = GetNetworkLoadPercent(net == _object_network.end() ? -1 : net->second);
		Owner owner = GetTileOwner(o->location.tile);
		switch (GetBuildingSpec(GetBuilding(o)).role) {
			case MetroPowerRole::Plant:
				items.push_back({o->location.tile, owner, MetroPowerMapKind::Plant, 1, load});
				break;
			case MetroPowerRole::Substation: {
				auto it = _substations.find(o->index.base());
				bool powered = it != _substations.end() && it->second.powered;
				items.push_back({o->location.tile, owner, MetroPowerMapKind::Substation, static_cast<uint8_t>(powered ? 1 : 2), load});
				break;
			}
			case MetroPowerRole::Vent: {
				auto it = _vents.find(o->index.base());
				uint8_t state = it == _vents.end() ? 0 : (it->second.grid ? 1 : (it->second.diesel ? 2 : 0));
				items.push_back({o->location.tile, owner, MetroPowerMapKind::Vent, state, load});
				break;
			}
		}
	}
	return items;
}

uint MetroPowerSubstationRadius()
{
	return METRO_POWER_SUBSTATION_RADIUS;
}

uint MetroPowerVentRadius()
{
	return METRO_POWER_VENT_RADIUS;
}

uint MetroPowerGetTrainPowerPercent(const Vehicle *front)
{
	if (_train_power_percent.empty()) return 100;
	auto it = _train_power_percent.find(front->index.base());
	return it == _train_power_percent.end() ? 100 : it->second;
}

/** The power for the acceleration of a train: with a part of the power it does not get faster than the same part of its speed. */
uint MetroPowerGetTraction(const Vehicle *front)
{
	const uint percent = MetroPowerGetTrainPowerPercent(front);
	if (percent == 0 || percent >= 100) return percent;
	return front->cur_speed > front->vcache.cached_max_speed * percent / 100 ? 0 : percent;
}

/** Whether a vent shaft of the company within @p radius of the area works (from the grid or on the diesel). */
bool MetroPowerHasWorkingVentNear(const TileArea &area, uint radius, Owner owner)
{
	int left = TileX(area.tile), top = TileY(area.tile), right = left + area.w - 1, bottom = top + area.h - 1;
	for (const auto &[object, vent] : _vents) {
		if (!vent.grid && !vent.diesel) continue;
		const Object *o = GetPowerObject(object);
		if (o == nullptr || GetTileOwner(o->location.tile) != owner) continue;
		int x = TileX(o->location.tile), y = TileY(o->location.tile);
		int d = std::max({0, left - x, x - right, top - y, y - bottom});
		if (d <= static_cast<int>(radius)) return true;
	}
	return false;
}

/** Monthly upkeep of the lines and buildings. */
static void PayUpkeep()
{
	std::map<uint8_t, Money> costs;
	for (const auto &[tile, owner] : _metro_power_lines) costs[LineOwner(owner)] += (_price[Price::BuildRail] >> METRO_POWER_LINE_UPKEEP_SHIFT) * GetLineLength(TileIndex{tile}, owner);
	for (const Object *o : Object::Iterate()) {
		if (!IsMetroPowerObject(o->type)) continue;
		MetroPowerBuilding building = GetBuilding(o);
		Money &cost = costs[GetTileOwner(o->location.tile).base()];
		cost += GetMetroPowerBuildingCost(building) * GetBuildingSpec(building).upkeep_percent / 100 / 12;
		if (_metro_power_batteries.contains(o->index.base())) cost += GetMetroPowerBatteryCost() * METRO_POWER_BATTERY_UPKEEP_PERCENT / 100 / 12;
	}
	for (const auto &[company, cost] : costs) {
		if (!Company::IsValidID(CompanyID{company}) || cost == 0) continue;
		SubtractMoneyFromCompany(CompanyID{company}, CommandCost(ExpensesType::Property, cost));
	}
}

/** Daily cost of the emergency diesel generators. */
static void PayDiesel()
{
	std::map<uint8_t, Money> costs;
	for (const auto &[object, vent] : _vents) {
		const Object *o = GetPowerObject(object);
		if (o != nullptr && vent.diesel) costs[GetTileOwner(o->location.tile).base()] += _price[Price::TownAction] >> METRO_POWER_DIESEL_COST_SHIFT;
	}
	for (const auto &[company, cost] : costs) {
		if (!Company::IsValidID(CompanyID{company})) continue;
		SubtractMoneyFromCompany(CompanyID{company}, CommandCost(ExpensesType::Property, cost));
	}
}

static const IntervalTimer<TimerGameTick> _metro_power_ticks({TimerGameTick::Priority::MetroPower, 1}, [](auto) {
	/* By the saved tick counter: the phase of a longer timer is lost by loading, so the clients of a network game would differ. */
	if (_tick_counter % METRO_POWER_UPDATE_TICKS == 0) UpdatePower(METRO_POWER_UPDATE_TICKS);
});

/** Step of the animations of the grid. */
static uint GetPowerFrame()
{
	return static_cast<uint>(_tick_counter / METRO_WIND_FRAME_TICKS);
}

/** Whether a substation under voltage sparks now. */
static bool IsSubstationSparking(uint32_t object)
{
	const uint step = (GetPowerFrame() + object * 7) % 24;
	return step == 0 || step == 2;
}

/** Whether the signs over the substations without power are shown now: they blink. */
static bool IsPowerSignShown()
{
	return GetPowerFrame() % 10 < 6;
}

/** Image of a substation in #MetroSpriteId::SubstationState. */
uint MetroPowerGetSubstationImage(uint32_t object)
{
	static const uint images[] = {0, 3, 2};
	auto it = _substations.find(object);
	const uint look = it == _substations.end() ? 2 : GetSubstationLook(it->second);
	return (_metro_power_batteries.contains(object) ? 4 : 0) + (look == 0 && IsSubstationSparking(object) ? 1 : images[look]);
}

/** The blades of the wind turbines turn, the water falls, substations spark or blink; tiles off the screen cost nothing. */
static const IntervalTimer<TimerGameTick> _metro_wind_ticks({TimerGameTick::Priority::None, METRO_WIND_FRAME_TICKS}, [](auto) {
	if (!MetroHasSprite(MetroSpriteId::WindTurbine)) return;
	for (const MetroPowerPlantState &state : _metro_power_plants) {
		if (state.kind != 0) continue;
		const Object *o = Object::GetIfValid(state.id);
		if (o != nullptr && (o->type == OBJECT_METRO_WIND_PLANT || o->type == OBJECT_METRO_HYDRO_DAM)) MarkTileDirtyByTile(o->location.tile);
	}
	const uint blink = GetPowerFrame() % 10;
	for (const auto &[object, state] : _substations) {
		const bool changes = GetSubstationLook(state) == 0 ? (GetPowerFrame() + object * 7) % 24 <= 3 : (blink == 0 || blink == 6);
		if (!changes) continue;
		const Object *o = Object::GetIfValid(object);
		if (o != nullptr) MarkTileDirtyByTile(o->location.tile);
	}
});

static void CountBlackoutDays();

/** Days the fuel of a plant lasts at its average load, UINT_MAX when it burns none. */
static uint GetFuelDays(const MetroPowerPlantState &state)
{
	const uint64_t per_month = GetPlantFuelPerMonth(state);
	auto it = _plant_average_kw.find({state.kind, state.id});
	const uint64_t load = it == _plant_average_kw.end() ? state.used_kw : it->second;
	if (per_month == 0 || load == 0) return UINT_MAX;
	return static_cast<uint>(std::min<uint64_t>(static_cast<uint64_t>(state.fuel) * 30 * GetPlantNominalKw(state) / (per_month * load), 9999));
}

/** Daily, only for this player: tell about a shortage while there is time to do something. */
static void CheckWarnings()
{
	std::set<std::pair<uint8_t, uint32_t>> plants;
	for (const MetroPowerPlantState &state : _metro_power_plants) {
		plants.emplace(state.kind, state.id);
		auto [it, is_new] = _plant_average_kw.try_emplace({state.kind, state.id}, state.used_kw);
		if (!is_new) it->second = static_cast<uint32_t>((static_cast<uint64_t>(it->second) * 7 + state.used_kw) / 8);
	}
	std::erase_if(_plant_average_kw, [&](const auto &it) { return !plants.contains(it.first); });
	std::erase_if(_fuel_warned, [&](const auto &it) { return !plants.contains(it); });
	if (!Company::IsValidID(_local_company)) return;

	auto check_fuel = [&](const MetroPowerPlantState *state, TileIndex tile, StringID name) {
		if (state == nullptr) return;
		const uint days = GetFuelDays(*state);
		const std::pair<uint8_t, uint32_t> key{state->kind, state->id};
		if (days > METRO_POWER_WARN_FUEL_DAYS_OVER) _fuel_warned.erase(key);
		if (days >= METRO_POWER_WARN_FUEL_DAYS || state->output == 0 || !_fuel_warned.insert(key).second) return;
		AddTileNewsItem(GetEncodedString(STR_METRO_POWER_NEWS_FUEL, name, days), NewsType::Advice, tile);
	};
	for (const PowerNetwork &net : _networks) {
		if (net.owner != _local_company) continue;
		for (uint32_t object : net.plants) {
			if (const Object *o = GetPowerObject(object); o != nullptr) check_fuel(FindPlantState(0, object), o->location.tile, GetMetroPowerBuildingName(GetBuilding(o)));
		}
		for (uint32_t ind : net.industries) {
			if (const Industry *i = Industry::GetIfValid(ind); i != nullptr) check_fuel(FindPlantState(1, ind), i->location.tile, GetIndustrySpec(i->type)->name);
		}
		if (net.substations.empty() || net.capacity_kw == 0) continue;
		const uint32_t key = net.substations.front();
		const Object *o = GetPowerObject(key);
		const uint64_t load = static_cast<uint64_t>(net.peak_kw) * 100 / net.capacity_kw;
		if (load < METRO_POWER_WARN_LOAD_OVER) _load_warned.erase(key);
		if (o == nullptr || load < METRO_POWER_WARN_LOAD || !_load_warned.insert(key).second) continue;
		/* Too late for a warning when the power is short already: that has its own news. */
		if (net.supplied_kw < net.vent_demand_kw + net.track_demand_kw) continue;
		AddTileNewsItem(GetEncodedString(STR_METRO_POWER_NEWS_LOAD, net.peak_kw, net.capacity_kw), NewsType::Advice, o->location.tile);
	}
}

/** Find the towns with electricity: a working substation has at least one of their houses in its area. */
static void UpdateTownPower(bool news)
{
	std::map<uint16_t, CompanyMask> old;
	old.swap(_town_power);
	std::map<uint16_t, TileIndex> places;
	for (const auto &[object, state] : _substations) {
		const Object *o = Object::GetIfValid(object);
		if (!state.powered || o == nullptr || !IsMetroPowerObject(o->type)) continue;
		const Owner owner = GetTileOwner(o->location.tile);
		if (!Company::IsValidID(owner)) continue;
		for (TileIndex t : GetTilesAround(o->location.tile, METRO_POWER_SUBSTATION_RADIUS)) {
			if (!IsTileType(t, TileType::House)) continue;
			const uint16_t town = GetTownIndex(t).base();
			_town_power[town].Set(owner);
			auto [it, inserted] = places.try_emplace(town, t);
			if (!inserted && t < it->second) it->second = t;
		}
	}
	for (const auto &[town, companies] : _town_power) {
		if (!old.contains(town)) SetWindowDirty(WindowClass::TownView, TownID{town});
		if (!companies.Test(_local_company) || !_town_news.insert(town).second || !news) continue;
		AddTileNewsItem(GetEncodedString(STR_METRO_POWER_NEWS_TOWN, TownID{town}), NewsType::ArrivalCompany, places[town]);
	}
	for (const auto &[town, companies] : old) {
		if (!_town_power.contains(town)) SetWindowDirty(WindowClass::TownView, TownID{town});
	}
}

/** Every month the towns like the companies that give them electricity more. */
static void RaiseTownRatings()
{
	for (const auto &[town, companies] : _town_power) {
		Town *t = Town::GetIfValid(TownID{town});
		if (t == nullptr) continue;
		for (const Company *c : Company::Iterate()) {
			if (!companies.Test(c->index)) continue;
			Backup<CompanyID> cur_company(_current_company, c->index, FILE_LINE);
			ChangeTownRating(t, METRO_POWER_TOWN_RATING_STEP, METRO_POWER_TOWN_RATING_MAX, DoCommandFlags{DoCommandFlag::Execute});
			cur_company.Restore();
		}
	}
}

bool MetroPowerTownHasPower(const Town *t)
{
	return _town_power.contains(t->index.base());
}

/** Growth interval of a town: shorter with electricity. */
uint MetroPowerAdjustGrowthRate(const Town *t, uint rate)
{
	return MetroPowerTownHasPower(t) ? std::max(rate * METRO_POWER_TOWN_GROWTH_PERCENT / 100, 1u) : rate;
}

static const IntervalTimer<TimerGameCalendar> _metro_power_daily({TimerGameCalendar::Trigger::Day, TimerGameCalendar::Priority::MetroPower}, [](auto) {
	ValidatePowerLines();
	MetroPowerMarkDirty(); // Industries open and close, objects change owners: cheap enough to rebuild once a day.
	UpdatePlantsDaily();
	PayDiesel();
	CountBlackoutDays();
	UpdateTownPower(true);
	CheckWarnings();
});

static const IntervalTimer<TimerGameCalendar> _metro_power_monthly({TimerGameCalendar::Trigger::Month, TimerGameCalendar::Priority::MetroPower}, [](auto) {
	PayUpkeep();
	RaiseTownRatings();
});

std::vector<MetroPowerRuntimeRecord> MetroPowerGetRuntime()
{
	std::vector<MetroPowerRuntimeRecord> records;
	for (const auto &[train, percent] : _train_power_percent) records.push_back({0, train, percent});
	for (const auto &[object, vent] : _vents) records.push_back({1, object, static_cast<uint8_t>((vent.grid ? 1 : 0) | (vent.diesel ? 2 : 0))});
	return records;
}

static std::optional<std::vector<MetroPowerRuntimeRecord>> _loaded_runtime; ///< From the savegame, for #MetroPowerAfterLoad.

void MetroPowerSetLoadedRuntime(std::vector<MetroPowerRuntimeRecord> &&records)
{
	_loaded_runtime = std::move(records);
}

MetroPowerCompanyInfo MetroPowerGetCompanyInfo(CompanyID company)
{
	MetroPowerCompanyInfo info;
	for (const PowerNetwork &net : _networks) {
		if (net.owner != company) continue;
		info.capacity_kw += net.capacity_kw;
		info.demand_kw += net.vent_demand_kw + net.track_demand_kw;
	}
	for (const auto &[object, state] : _substations) {
		const Object *o = Object::GetIfValid(object);
		if (o == nullptr || GetTileOwner(o->location.tile) != company) continue;
		info.substations++;
		if (!state.powered) info.substations_off++;
	}
	for (const auto &[train, percent] : _train_power_percent) {
		const Vehicle *t = Vehicle::GetIfValid(train);
		if (percent == 0 && t != nullptr && t->owner == company) info.trains_unpowered++;
	}
	if (auto it = _metro_power_companies.find(company.base()); it != _metro_power_companies.end()) {
		info.blackout_days = it->second.blackout_days;
		info.blackout_days_last_year = it->second.blackout_days_last_year;
	}
	return info;
}

/** The days with a blackout are counted for the yearly article. */
static void CountBlackoutDays()
{
	if (CalTime::CurMonth() == 0 && CalTime::CurDay() == 1) {
		for (auto &[company, state] : _metro_power_companies) {
			state.blackout_days_last_year = state.blackout_days;
			state.blackout_days = 0;
		}
	}
	for (const auto &[company, tile] : _company_blackout) {
		MetroPowerCompanyState &state = _metro_power_companies[company];
		state.company = company;
		state.blackout_days++;
	}
}

void MetroPowerReset()
{
	_loaded_runtime.reset();
	_metro_power_lines.clear();
	_metro_power_plants.clear();
	_metro_power_companies.clear();
	_networks.clear();
	_object_network.clear();
	_line_network.clear();
	_industry_networks.clear();
	_substations.clear();
	_vents.clear();
	_train_power_percent.clear();
	_train_stop_news.clear();
	_company_blackout.clear();
	_metro_power_batteries.clear();
	_company_substations.clear();
	_track_sections.clear();
	_section_substations.clear();
	_plant_average_kw.clear();
	_fuel_warned.clear();
	_load_warned.clear();
	_shortage_news_tick = 0;
	_town_power.clear();
	_town_news.clear();
	_train_signs.clear(); // The texts go with all others.
	_topology_dirty = true;
}

/**
 * Saves before metro_power v4: wind farms gave the same everywhere, and maglev trains needed no power. When a player has
 * such trains already they go on without it, else the whole line would stand; the setting can be switched on later.
 */
void MetroPowerConvertBeforeV4()
{
	UpdatePlaceOutputs();
	_settings_game.vehicle.metro_maglev_needs_grid = true;
	for (const Train *t : Train::Iterate()) {
		if (!t->IsFrontEngine() || !Company::IsValidHumanID(t->owner) || t->GetAccelerationType() != VehicleAccelerationModel::Maglev) continue;
		_settings_game.vehicle.metro_maglev_needs_grid = false;
		break;
	}
}

/** Saves before metro_power v5: trams needed no power. A player who has some already keeps them running, as with the maglev. */
void MetroPowerConvertBeforeV5()
{
	_settings_game.vehicle.metro_trams_need_grid = true;
	for (const RoadVehicle *v : RoadVehicle::Iterate()) {
		if (!v->IsFrontEngine() || !Company::IsValidHumanID(v->owner) || !TramNeedsGrid(v)) continue;
		_settings_game.vehicle.metro_trams_need_grid = false;
		break;
	}
}

void MetroPowerAfterLoad()
{
	_topology_dirty = true;
	_train_stop_news.clear();
	_company_blackout.clear();
	const std::vector<MetroPowerPlantState> plants = _metro_power_plants;
	UpdatePower();
	UpdateTownPower(false);
	if (_loaded_runtime.has_value()) {
		/* Not the values of this moment but those of the last update before saving: a client that joins a network game
		 * must not know more than the server, or its trains drive differently until the next update. */
		_metro_power_plants = plants;
		_train_power_percent.clear();
		for (auto &[object, vent] : _vents) vent.grid = vent.diesel = false;
		for (const MetroPowerRuntimeRecord &r : *_loaded_runtime) {
			if (r.kind == 0) {
				_train_power_percent[r.id] = r.value;
			} else if (auto it = _vents.find(r.id); it != _vents.end()) {
				it->second.grid = HasBit(r.value, 0);
				it->second.diesel = HasBit(r.value, 1);
			}
		}
		_loaded_runtime.reset();
	}
	/* Trains stopped without power before saving are already reported; do not repeat the news. */
	for (const auto &[train, percent] : _train_power_percent) {
		if (percent == 0) _train_stop_news.insert(train);
	}
}

/* ---------------------------------------------------------------------------------------------- */
/* Information for windows                                                                        */
/* ---------------------------------------------------------------------------------------------- */

/** Network of the grid building or power station on the tile, -1 if none. */
static int GetNetworkAt(TileIndex tile)
{
	if (const Object *o = GetPowerObjectAt(tile); o != nullptr) {
		auto it = _object_network.find(o->index.base());
		return it == _object_network.end() ? -1 : it->second;
	}
	if (IsTileType(tile, TileType::Industry)) {
		uint32_t ind = GetIndustryIndex(tile).base();
		for (size_t n = 0; n < _networks.size(); n++) {
			if (std::ranges::find(_networks[n].industries, ind) != _networks[n].industries.end()) return static_cast<int>(n);
		}
	}
	return -1;
}

/** Line of the network window describing a plant. */
static std::string GetPlantLine(const MetroPowerPlantState &state, StringID name, uint share)
{
	uint32_t capacity = GetPlantCapacityKw(state) / share;
	uint32_t nominal = GetPlantNominalKw(state) / share;
	if (GetPlantFuelPerMonth(state) == 0) return GetString(STR_METRO_POWER_PLANT_LINE, name, capacity, nominal);
	const uint days = GetFuelDays(state);
	if (state.fuel > 0 && days != UINT_MAX) return GetString(STR_METRO_POWER_PLANT_FUEL_DAYS_LINE, name, capacity, nominal, state.fuel, days);
	return GetString(STR_METRO_POWER_PLANT_FUEL_LINE, name, capacity, nominal, state.fuel);
}

MetroPowerNetworkInfo MetroPowerGetNetworkInfo(TileIndex tile)
{
	MetroPowerNetworkInfo info;
	if (_topology_dirty) {
		/* Windows of a network game wait for the next update, the power of the trains must not change on one client only. */
		if (_networking) return info;
		UpdatePower();
	}
	int n = GetNetworkAt(tile);
	if (n < 0) return info;
	const PowerNetwork &net = _networks[n];
	info.valid = true;
	info.owner = net.owner;
	info.capacity_kw = net.capacity_kw;
	info.nominal_kw = net.nominal_kw;
	info.vent_demand_kw = net.vent_demand_kw;
	info.track_demand_kw = net.track_demand_kw;
	info.supplied_kw = net.supplied_kw;
	info.peak_kw = net.peak_kw;
	info.track_percent = net.track_percent;
	info.battery_kw = net.battery_kw;
	uint64_t charge = 0;
	for (uint32_t object : net.substations) {
		auto it = _metro_power_batteries.find(object);
		if (it == _metro_power_batteries.end()) continue;
		info.batteries++;
		charge += it->second;
	}
	if (info.batteries != 0) info.battery_percent = static_cast<uint>(charge * 100 / (static_cast<uint64_t>(METRO_POWER_BATTERY_MAX) * info.batteries));
	info.line_tiles = net.line_tiles;
	info.tracks_first = IsTracksFirst(net.owner);
	for (uint32_t object : net.substations) {
		const SubstationState &state = _substations[object];
		info.substations++;
		if (!state.powered) info.substations_off++;
		info.trains += state.trains;
		info.trains_unpowered += state.trains_unpowered;
	}
	for (uint32_t object : net.fed_vents) {
		const VentState &vent = _vents[object];
		info.vents++;
		if (vent.diesel) info.vents_diesel++;
		if (!vent.grid && !vent.diesel) info.vents_off++;
	}
	for (uint32_t object : net.plants) {
		const Object *o = Object::Get(object);
		info.plants.push_back(GetPlantLine(GetObjectPlantState(o), GetMetroPowerBuildingName(GetBuilding(o)), 1));
	}
	for (uint32_t ind : net.industries) {
		const Industry *i = Industry::Get(ind);
		info.plants.push_back(GetPlantLine(GetIndustryPlantState(i), GetIndustrySpec(i->type)->name, std::max<uint>(_industry_networks[ind], 1)));
	}
	return info;
}

std::vector<std::string> MetroPowerGetBuildingLines(TileIndex tile)
{
	std::vector<std::string> lines;
	const Object *o = GetPowerObjectAt(tile);
	if (o == nullptr) return lines;
	MetroPowerBuilding building = GetBuilding(o);
	const MetroPowerBuildingSpec &spec = GetBuildingSpec(building);
	lines.push_back(GetString(spec.effect));
	switch (spec.role) {
		case MetroPowerRole::Plant: {
			const MetroPowerPlantState &state = GetObjectPlantState(o);
			if (spec.fuel != CT_INVALID) {
				CargoType fuel = GetCargoTypeByLabel(spec.fuel);
				if (IsValidCargoType(fuel)) lines.push_back(GetString(STR_METRO_POWER_FUEL_STOCK, CargoSpec::Get(fuel)->name, state.fuel, GetPlantCapacityKw(state)));
			}
			if (IsMetroPowerPlaceDependent(building)) lines.push_back(GetString(STR_METRO_POWER_PLACE_OUTPUT, GetPlantCapacityKw(state), spec.power_kw));
			break;
		}

		case MetroPowerRole::Substation: {
			auto it = _substations.find(o->index.base());
			if (it != _substations.end()) {
				if (GetSubstationLook(it->second) == 1) {
					lines.push_back(GetString(STR_METRO_POWER_SUBSTATION_REDUCED, it->second.percent, it->second.demand_kw, it->second.trains));
				} else {
					lines.push_back(GetString(it->second.powered ? STR_METRO_POWER_SUBSTATION_ON : STR_METRO_POWER_SUBSTATION_OFF, it->second.demand_kw, it->second.trains));
				}
			}
			if (auto battery = _metro_power_batteries.find(o->index.base()); battery != _metro_power_batteries.end()) {
				lines.push_back(GetString(STR_METRO_POWER_BATTERY_LINE, static_cast<uint64_t>(battery->second) * 100 / METRO_POWER_BATTERY_MAX, METRO_POWER_BATTERY_KW));
			}
			break;
		}

		case MetroPowerRole::Vent: {
			auto it = _vents.find(o->index.base());
			StringID str = STR_METRO_POWER_VENT_OFF;
			if (it != _vents.end() && it->second.grid) str = STR_METRO_POWER_VENT_GRID;
			if (it != _vents.end() && it->second.diesel) str = STR_METRO_POWER_VENT_DIESEL;
			lines.push_back(GetString(str, spec.power_kw));
			break;
		}
	}
	auto net = _object_network.find(o->index.base());
	if (spec.role != MetroPowerRole::Vent && (net == _object_network.end() || (_networks[net->second].plants.empty() && _networks[net->second].industries.empty()))) lines.push_back(GetString(STR_METRO_POWER_NOT_CONNECTED));
	return lines;
}

std::vector<std::string> MetroPowerGetIndustryLines(const Industry *i)
{
	std::vector<std::string> lines;
	if (!IsMetroPowerStationIndustry(i)) return lines;
	const MetroPowerPlantState *state = FindPlantState(1, i->index.base());
	uint32_t fuel = state == nullptr ? 0 : state->fuel;
	uint32_t capacity = state == nullptr ? 0 : GetPlantCapacityKw(*state);
	lines.push_back(GetString(STR_METRO_POWER_INDUSTRY_STOCK, fuel, capacity, METRO_POWER_COAL_STATION_KW));
	lines.push_back(GetString(_industry_networks.contains(i->index.base()) ? STR_METRO_POWER_INDUSTRY_CONNECTED : STR_METRO_POWER_INDUSTRY_NOT_CONNECTED));
	return lines;
}

bool MetroPowerClickTile(TileIndex tile)
{
	if (GetPowerObjectAt(tile) == nullptr) return false;
	ShowMetroPowerNetworkWindow(tile);
	return true;
}

/* ---------------------------------------------------------------------------------------------- */
/* Drawing                                                                                        */
/* ---------------------------------------------------------------------------------------------- */

/** Whether the line on @p tile connects towards @p next: another line, a grid building or a power station. */
static bool LineConnects(TileIndex next, uint8_t owner)
{
	if (!IsValidTile(next)) return false;
	auto it = _metro_power_lines.find(next.base());
	if (it != _metro_power_lines.end()) return LineOwner(it->second) == owner;
	if (const Object *o = GetPowerObjectAt(next); o != nullptr) return GetTileOwner(next).base() == owner;
	return IsTileType(next, TileType::Industry) && IsMetroPowerStationIndustry(Industry::GetByTile(next));
}

static constexpr int METRO_LINE_WIRE_HEIGHT = 20;     ///< The wires hang on the pylon this high above its foot.
static constexpr int METRO_LINE_WIRE_MAX_RISE = 10;   ///< Steepest wire sprite, in pixels over half a tile.
static constexpr int METRO_LINE_BUILDING_DROP = 5;    ///< The wires go down to a building of the grid by this many pixels over half a tile.

/** Height of the foot of a pylon in the middle of the tile. */
static int GetPylonFootZ(TileIndex tile)
{
	if (IsMetroElevatedTile(tile)) return GetTileMaxPixelZ(tile);
	return GetSlopePixelZ(TileX(tile) * TILE_SIZE + TILE_SIZE / 2, TileY(tile) * TILE_SIZE + TILE_SIZE / 2);
}

/**
 * Draw the wires over half a tile.
 * @param ti the tile
 * @param axis direction of the line
 * @param half 0 for the half towards the north corner (lower coordinates), 1 for the other
 * @param z height of the wires where the half starts
 * @param rise how much higher they end
 */
static void DrawWires(const TileInfo *ti, Axis axis, int half, int z, int rise)
{
	bool transparent = IsTransparencySet(TransparencyOption::Catenary);
	rise = Clamp(rise, -METRO_LINE_WIRE_MAX_RISE, METRO_LINE_WIRE_MAX_RISE);
	int offset = half * TILE_SIZE / 2;
	int x = ti->x + (axis == Axis::X ? offset : 0);
	int y = ti->y + (axis == Axis::Y ? offset : 0);
	uint index = (axis == Axis::X ? 0 : 2 * METRO_LINE_WIRE_MAX_RISE + 1) + rise + METRO_LINE_WIRE_MAX_RISE;
	SpriteBounds bounds = axis == Axis::X ? SpriteBounds({0, 7, 0}, {8, 2, 1}, {0, -7, 0}) : SpriteBounds({7, 0, 0}, {2, 8, 1}, {-7, 0, 0});
	AddSortableSpriteToDraw(MetroSprite(MetroSpriteId::Wire, SPR_EMPTY_BOUNDING_BOX, index), PAL_NONE, x, y, z, bounds, transparent);
}

/** Height of the wires of a span after @p half half tiles: a straight line between the pylons and some sag. */
static int GetWireZ(int z_start, int z_end, int length, int half)
{
	const int n = length * 2;
	const int sag = length * length; // Deepest in the middle: 1, 4, 9 -> with the factor below 0, 2, 4 pixels.
	return (z_start * (n - half) + z_end * half) / n - (half * (n - half) * sag * 4) / (n * n * 2);
}

/** A blackout on the map: dark tracks at a substation without power and a blinking sign over it. */
static void DrawPowerState(const TileInfo *ti)
{
	if (_company_substations.empty() || _metro_underground_view) return;
	if (IsTileType(ti->tile, TileType::Object)) {
		const Object *o = Object::GetByTile(ti->tile);
		if (o->type != OBJECT_METRO_SUBSTATION || !MetroHasSprite(MetroSpriteId::PowerSign) || !IsPowerSignShown()) return;
		auto it = _substations.find(o->index.base());
		const uint look = it == _substations.end() ? 0 : GetSubstationLook(it->second);
		if (look == 0) return;
		AddSortableSpriteToDraw(MetroSprite(MetroSpriteId::PowerSign, SPR_EMPTY_BOUNDING_BOX, look == 2 ? 0 : 1), PAL_NONE, ti->x, ti->y, GetTileMaxPixelZ(ti->tile) + 36, SpriteBounds({0, 0, 0}, {TILE_SIZE, TILE_SIZE, 12}, {}), false);
		return;
	}
	Owner owner;
	const bool rail = IsTileType(ti->tile, TileType::Railway) || HasStationTileRail(ti->tile);
	if (rail) {
		if (!MetroPowerRailTypeNeedsGrid(GetRailType(ti->tile))) return;
		owner = GetTileOwner(ti->tile);
	} else {
		owner = MetroPowerGetTramTrackOwner(ti->tile);
	}
	if (owner == INVALID_OWNER) return;
	const uint32_t sub = FindTrackSubstation(owner.base(), ti->tile, !rail);
	if (sub == UINT32_MAX) return;
	auto it = _substations.find(sub);
	if (it == _substations.end() || it->second.powered) return;
	for (int i = 0; i < 2; i++) DrawGroundSprite((SPR_FLAT_BARE_LAND + SlopeToSpriteOffset(ti->tileh)) | (1U << PALETTE_MODIFIER_TRANSPARENT), PALETTE_TO_TRANSPARENT);
}

/** Pylons in the middle of their tiles and the wires over every tile that a span passes. */
void MetroPowerDrawTile(const TileInfo *ti)
{
	DrawPowerState(ti);
	if (_metro_power_lines.empty()) return;

	/* Spans that start behind this tile and reach it. */
	for (Axis axis : {Axis::X, Axis::Y}) {
		for (int d = 1; d <= METRO_POWER_LINE_MAX_SPAN; d++) {
			TileIndex start = TileAlong(ti->tile, axis, -d);
			if (start == INVALID_TILE) break;
			auto from = _metro_power_lines.find(start.base());
			if (from == _metro_power_lines.end()) continue;
			const uint8_t owner = LineOwner(from->second);
			int length = FindPylon(start, axis, 1, owner);
			if (length < d || (length > 1 && (from->second & SpanBit(axis)) == 0)) continue;
			int z0 = GetPylonFootZ(start) + METRO_LINE_WIRE_HEIGHT;
			int z1 = GetPylonFootZ(TileAlong(start, axis, length)) + METRO_LINE_WIRE_HEIGHT;
			for (int half = 0; half < (d == length ? 1 : 2); half++) {
				int from_z = GetWireZ(z0, z1, length, d * 2 - 1 + half);
				DrawWires(ti, axis, half, from_z, GetWireZ(z0, z1, length, d * 2 + half) - from_z);
			}
		}
	}

	auto it = _metro_power_lines.find(ti->tile.base());
	if (it == _metro_power_lines.end()) return;
	const uint8_t owner = LineOwner(it->second);
	const int foot = GetPylonFootZ(ti->tile);
	const int z = foot + METRO_LINE_WIRE_HEIGHT;
	bool along[2] = {false, false};
	for (Axis axis : {Axis::X, Axis::Y}) {
		bool &line = along[to_underlying(axis)];
		/* The first half tile of the wires to the next pylon. */
		int length = FindPylon(ti->tile, axis, 1, owner);
		if (length == 1 || (length > 1 && (it->second & SpanBit(axis)) != 0)) {
			DrawWires(ti, axis, 1, z, GetWireZ(z, GetPylonFootZ(TileAlong(ti->tile, axis, length)) + METRO_LINE_WIRE_HEIGHT, length, 1) - z);
			line = true;
		}
		line |= FindPylon(ti->tile, axis, -1, owner) == 1 || GetSpanLength(ti->tile, axis, -1, owner) != 0;
		/* Wires down to a building of the grid. */
		for (int dir : {-1, 1}) {
			TileIndex next = TileAlong(ti->tile, axis, dir);
			if (next == INVALID_TILE || _metro_power_lines.contains(next.base()) || !LineConnects(next, owner)) continue;
			if (dir > 0) {
				DrawWires(ti, axis, 1, z, -METRO_LINE_BUILDING_DROP);
			} else {
				DrawWires(ti, axis, 0, z - METRO_LINE_BUILDING_DROP, METRO_LINE_BUILDING_DROP);
			}
			line = true;
		}
	}
	AddSortableSpriteToDraw(MetroSprite(MetroSpriteId::Pylon, SPR_PYLON_BASE, along[0] && along[1] ? 2 : (along[1] ? 1 : 0)), PAL_NONE, ti->x, ti->y, foot, SpriteBounds({6, 6, 0}, {4, 4, 24}, {-6, -6, 0}), IsTransparencySet(TransparencyOption::Catenary));
}

/* ---------------------------------------------------------------------------------------------- */
/* Console                                                                                        */
/* ---------------------------------------------------------------------------------------------- */

/** Company that builds for console commands: the local one, or the first company when there is none (headless tests). */
static CompanyID GetConsoleCompany()
{
	if (Company::IsValidID(_local_company)) return _local_company;
	for (const Company *c : Company::Iterate()) return c->index;
	return CompanyID::Invalid();
}

static void PrintConsoleResult(const CommandCost &ret)
{
	if (ret.Succeeded()) {
		IConsolePrint(CC_INFO, "Done, cost {}.", ret.GetCost());
	} else {
		IConsolePrint(CC_ERROR, "Failed: {}", GetString(ret.GetErrorMessage()));
	}
}

/** For tests: dams on the first rivers of the map, their price and power; the river comes back when they are removed. */
static void RunDamSelfTest()
{
	const DoCommandFlags exec{DoCommandFlag::Execute};
	const CompanyID company = GetConsoleCompany();
	Backup<CompanyID> cur_company(_current_company, company, FILE_LINE);
	const Money old_money = Company::Get(company)->money;
	Company::Get(company)->money = std::max<Money>(old_money, 1000000000);
	uint failed = 0;
	auto check = [&](std::string_view name, bool ok) {
		if (!ok) failed++;
		IConsolePrint(ok ? CC_INFO : CC_ERROR, "{}: {}", ok ? "ok" : "FAIL", name);
	};
	auto build = [&](MetroPowerBuilding type, TileIndex t) {
		CommandCost a = Command<Commands::MetroBuildPowerObject>::Do({}, t, to_underlying(type));
		CommandCost b = Command<Commands::MetroBuildPowerObject>::Do(exec, t, to_underlying(type));
		return a.Succeeded() && b.Succeeded() && a.GetCost() == b.GetCost();
	};
	auto net_of = [&](TileIndex t) {
		UpdatePower();
		int n = GetNetworkAt(t);
		return n < 0 ? nullptr : &_networks[n];
	};
	/* Dams on the first rivers of the map: price, power, the river comes back. */
	uint sites = 0;
	std::array<bool, 4> seen_side{};
	for (TileIndex t(0); t < Map::Size() && sites < 40; t++) {
		DiagDirection lower;
		if (!IsValidTile(t) || !GetDamSite(t, lower) || IsBridgeAbove(t)) continue;
		if (seen_side[to_underlying(lower)] && sites >= 8) continue;
		sites++;
		seen_side[to_underlying(lower)] = true;
		const uint32_t kw = GetHydroKw(t, lower);
		bool ok = build(MetroPowerBuilding::HydroDam, t);
		ok = ok && IsTileType(t, TileType::Object) && GetObjectPlantState(Object::GetByTile(t)).output == kw * 1000 / 10000 && net_of(t) != nullptr && net_of(t)->capacity_kw + 10 >= kw && kw > static_cast<uint32_t>(METRO_POWER_HYDRO_BASE_KW);
		ok = ok && !build(MetroPowerBuilding::HydroDam, t);
		ok = ok && Command<Commands::LandscapeClear>::Do(exec, t).Succeeded();
		check(fmt::format("dam at {} x {}, side {}: {} kW, removed", TileX(t), TileY(t), to_underlying(lower), kw), ok && GetDamSite(t, lower));
	}
	if (sites == 0) IConsolePrint(CC_DEFAULT, "  no river on a slope on this map");
	Company::Get(company)->money = old_money;
	cur_company.Restore();
	UpdatePower();
	IConsolePrint(failed == 0 ? CC_INFO : CC_ERROR, "Dam self test: {} places, {} failed.", sites, failed);
}

/** For tests: a substation with a wind farm beside a house makes the town glad, without power or out of reach it does not. */
static void RunTownSelfTest()
{
	const DoCommandFlags exec{DoCommandFlag::Execute};
	const CompanyID company = GetConsoleCompany();
	Backup<CompanyID> cur_company(_current_company, company, FILE_LINE);
	const Money old_money = Company::Get(company)->money;
	Company::Get(company)->money = std::max<Money>(old_money, 1000000000);
	uint failed = 0, tested = 0;
	auto check = [&](std::string_view name, bool ok) {
		if (!ok) failed++;
		IConsolePrint(ok ? CC_INFO : CC_ERROR, "{}: {}", ok ? "ok" : "FAIL", name);
	};
	auto build = [&](MetroPowerBuilding type, TileIndex t) { return Command<Commands::MetroBuildPowerObject>::Do(exec, t, to_underlying(type)).Succeeded(); };
	auto can = [&](MetroPowerBuilding type, TileIndex t) { return Command<Commands::MetroBuildPowerObject>::Do({}, t, to_underlying(type)).Succeeded(); };
	auto refresh = [&]() { UpdatePower(); UpdateTownPower(false); };
	const int rad = METRO_POWER_SUBSTATION_RADIUS;
	refresh();
	for (Town *t : Town::Iterate()) {
		if (tested >= 5) break;
		if (MetroPowerTownHasPower(t)) continue;
		/* The first two free tiles at the edge of the area of a substation: one house in reach is enough. */
		TileIndex sub = INVALID_TILE;
		int fewest = INT_MAX;
		for (TileIndex tile : GetTilesAround(t->xy, 24)) {
			if (!IsValidTile(tile) || TileX(tile) + 2 >= Map::MaxX() || HasMetroPowerLine(tile)) continue;
			int houses = 0;
			for (TileIndex h : GetTilesAround(tile, rad)) houses += IsTileType(h, TileType::House) && GetTownIndex(h) == t->index ? 1 : 0;
			if (houses == 0 || houses >= fewest || !can(MetroPowerBuilding::Substation, tile) || !can(MetroPowerBuilding::WindPlant, tile + TileDiffXY(1, 0))) continue;
			fewest = houses;
			sub = tile;
		}
		if (sub == INVALID_TILE) continue;
		tested++;
		const TileIndex wind = sub + TileDiffXY(1, 0);
		IConsolePrint(CC_DEFAULT, "--- {} at {} x {}, houses in reach: {}", t->GetCachedName(), TileX(sub), TileY(sub), fewest);
		check("substation built", build(MetroPowerBuilding::Substation, sub));
		refresh();
		check("  without a plant the town is not glad", !MetroPowerTownHasPower(t) && MetroPowerAdjustGrowthRate(t, 200) == 200);
		check("  wind farm built", build(MetroPowerBuilding::WindPlant, wind));
		refresh();
		check("  the town is glad and grows faster", MetroPowerTownHasPower(t) && MetroPowerAdjustGrowthRate(t, 200) == 200 * METRO_POWER_TOWN_GROWTH_PERCENT / 100);
		const int16_t old_rating = t->ratings[company];
		const bool had_rating = t->have_ratings.Test(company);
		t->ratings[company] = 0;
		RaiseTownRatings();
		check("  the rating rises", t->ratings[company] == METRO_POWER_TOWN_RATING_STEP);
		for (int i = 0; i < 100; i++) RaiseTownRatings();
		check("  up to the limit", t->ratings[company] == METRO_POWER_TOWN_RATING_MAX);
		t->ratings[company] = old_rating;
		if (!had_rating) t->have_ratings.Reset(company);
		check("  wind farm removed", Command<Commands::LandscapeClear>::Do(exec, wind).Succeeded());
		refresh();
		check("  no power, not glad", !MetroPowerTownHasPower(t));
		check("  substation removed", Command<Commands::LandscapeClear>::Do(exec, sub).Succeeded());
	}
	Company::Get(company)->money = old_money;
	cur_company.Restore();
	refresh();
	IConsolePrint(failed == 0 ? CC_INFO : CC_ERROR, "Town self test: {} towns, {} failed.", tested, failed);
}

/**
 * For tests: lines, buildings, networks, supply and removal on a free flat square, then random lines with the checks that
 * have to hold for any grid. Prints one line per check; everything is cleared afterwards.
 */
static void RunPowerSelfTest()
{
	static constexpr int SIZE = 18;
	const DoCommandFlags exec{DoCommandFlag::Execute};
	const CompanyID company = GetConsoleCompany();
	const uint8_t owner = company.base();

	TileIndex origin = INVALID_TILE;
	for (TileIndex t(0); t < Map::Size() && origin == INVALID_TILE; t++) {
		if (TileX(t) < 4 || TileY(t) < 4 || TileX(t) + SIZE + 4 >= Map::MaxX() || TileY(t) + SIZE + 4 >= Map::MaxY()) continue;
		bool good = true;
		for (TileIndex a : TileArea(TileXY(TileX(t) - 2, TileY(t) - 2), SIZE + 4, SIZE + 4)) {
			good = (IsTileType(a, TileType::Clear) || IsTileType(a, TileType::Trees)) && GetTileSlope(a) == SLOPE_FLAT && !IsBridgeAbove(a) && !HasMetroPowerLine(a);
			if (!good) break;
		}
		if (good) origin = t;
	}
	if (origin == INVALID_TILE) {
		IConsolePrint(CC_ERROR, "No free flat square.");
		return;
	}
	Backup<CompanyID> cur_company(_current_company, company, FILE_LINE);
	const bool old_priority = IsTracksFirst(company);
	const Money old_money = Company::Get(company)->money;
	Company::Get(company)->money = std::max<Money>(old_money, 1000000000);

	uint passed = 0;
	uint failed = 0;
	auto at = [&](int x, int y) { return TileXY(TileX(origin) + x, TileY(origin) + y); };
	auto check = [&](std::string_view name, bool ok) {
		(ok ? passed : failed)++;
		IConsolePrint(ok ? CC_INFO : CC_ERROR, "{}: {}", ok ? "ok" : "FAIL", name);
	};
	/* Test run and execution agree on success and price. */
	auto both = [&](auto &&command) {
		const DoCommandFlags flags{DoCommandFlag::Auto, DoCommandFlag::NoWater}; // As CMD_AUTO | CMD_NO_WATER of the commands.
		CommandCost a = command(flags);
		if (a.Failed()) return false;
		CommandCost b = command(DoCommandFlags{flags}.Set(DoCommandFlag::Execute));
		return b.Succeeded() && a.GetCost() == b.GetCost();
	};
	auto line = [&](TileIndex a, TileIndex b, bool remove = false) {
		return both([&](DoCommandFlags flags) { return Command<Commands::MetroBuildPowerLine>::Do(flags, b, a, remove); });
	};
	auto build = [&](MetroPowerBuilding type, TileIndex t) {
		return both([&](DoCommandFlags flags) { return Command<Commands::MetroBuildPowerObject>::Do(flags, t, to_underlying(type)); });
	};
	const TileArea square(origin, SIZE, SIZE);
	auto pylons = [&]() {
		uint count = 0;
		for (TileIndex t : square) count += HasMetroPowerLine(t) ? 1 : 0;
		return count;
	};
	auto clear = [&]() {
		if (pylons() != 0) Command<Commands::MetroBuildPowerLine>::Do(exec, at(SIZE - 1, 0), origin, true);
		for (int y = 1; y < SIZE; y++) Command<Commands::MetroBuildPowerLine>::Do(exec, at(SIZE - 1, y), at(0, y), true);
		for (TileIndex t : square) {
			if (!IsTileType(t, TileType::Clear)) Command<Commands::LandscapeClear>::Do(exec, t);
		}
		bool clean = pylons() == 0;
		for (TileIndex t : square) clean &= IsTileType(t, TileType::Clear);
		check("  cleared", clean);
	};
	auto net_of = [&](TileIndex t) {
		UpdatePower();
		int n = GetNetworkAt(t);
		return n < 0 ? nullptr : &_networks[n];
	};
	auto connected = [&](TileIndex a, TileIndex b) {
		UpdatePower();
		return GetNetworkAt(a) >= 0 && GetNetworkAt(a) == GetNetworkAt(b);
	};
	auto says = [&](TileIndex t, StringID str) {
		const std::vector<std::string> lines = MetroPowerGetBuildingLines(t);
		return std::ranges::find(lines, GetString(str)) != lines.end();
	};
	const MetroPowerBuilding plant = IsMetroPowerBuildingAvailable(MetroPowerBuilding::NuclearPlant) ? MetroPowerBuilding::NuclearPlant : MetroPowerBuilding::GasPlant;

	for (bool along_x : {true, false}) {
		auto p = [&](int along, int across) { return along_x ? at(along, across) : at(across, along); };
		IConsolePrint(CC_DEFAULT, "--- along {}", along_x ? "x" : "y");
		check("line of 10 tiles", line(p(1, 3), p(10, 3)));
		check("  four pylons", pylons() == 4 && HasMetroPowerLine(p(1, 3)) && HasMetroPowerLine(p(10, 3)));
		check("  again: refused", !line(p(1, 3), p(10, 3)));
		check("  a part of it: refused", !line(p(4, 3), p(7, 3)));
		check("  longer", line(p(10, 3), p(14, 3)));
		check("  crossing", line(p(6, 0), p(6, 8)));
		check("  the crossing rests on a pylon", HasMetroPowerLine(p(6, 3)));
		check("  not straight: refused", !line(p(1, 1), p(5, 9)));
		check("  remove the middle", line(p(5, 3), p(5, 3), true));
		check("  nothing there: refused", !line(p(0, 12), p(9, 12), true));
		clear();
		check("line drawn backwards", line(p(10, 3), p(1, 3)));
		check("  four pylons", pylons() == 4);
		clear();
		check("single pylon", line(p(3, 3), p(3, 3)) && pylons() == 1);
		check("  joined by a line beside it", line(p(5, 3), p(9, 3)) && line(p(3, 3), p(5, 3)));
		clear();
		if (IsMetroPowerBuildingAvailable(MetroPowerBuilding::WindPlant)) {
			for (int i : {5, 6}) build(MetroPowerBuilding::VentShaft, p(i, 3));
			check("line over two buildings", line(p(2, 3), p(9, 3)) && HasMetroPowerLine(p(4, 3)) && HasMetroPowerLine(p(7, 3)));
			clear();
			for (int i : {5, 6, 7}) build(MetroPowerBuilding::VentShaft, p(i, 3));
			check("line over three buildings: refused", !line(p(2, 3), p(9, 3)) && pylons() == 0);
			clear();
		}
	}

	if (IsMetroPowerBuildingAvailable(plant)) {
		IConsolePrint(CC_DEFAULT, "--- networks");
		check("plant", build(plant, at(1, 1)));
		check("  on top of it: refused", !build(plant, at(2, 2)));
		check("substation", build(MetroPowerBuilding::Substation, at(12, 1)));
		check("  apart", !connected(at(1, 1), at(12, 1)));
		check("  says that it is not connected", says(at(12, 1), STR_METRO_POWER_NOT_CONNECTED));
		check("  no power", (UpdatePower(), !_substations[Object::GetByTile(at(12, 1))->index.base()].powered));
		check("line between them, ends on the buildings", line(at(2, 1), at(12, 1)));
		check("  connected", connected(at(1, 1), at(12, 1)));
		check("  does not say that it is not connected", !says(at(12, 1), STR_METRO_POWER_NOT_CONNECTED));
		check("  building on a pylon: refused", !build(MetroPowerBuilding::Substation, at(11, 1)));
		Command<Commands::MetroSetPowerPriority>::Do(exec, false);
		if (plant == MetroPowerBuilding::GasPlant) {
			check("  no oil, no power", net_of(at(1, 1))->capacity_kw == 0);
			MetroPowerPlantState &state = GetObjectPlantState(Object::GetByTile(at(1, 1)));
			state.fuel = 10;
			UpdatePlantsDaily();
			check("  oil: full power", net_of(at(1, 1))->capacity_kw == GetMetroPowerBuildingPowerKw(plant));
			GetObjectPlantState(Object::GetByTile(at(1, 1))).fuel = 0;
			for (int i = 0; i < 15; i++) UpdatePlantsDaily();
			check("  half a month without oil: about half", IsInsideMM(net_of(at(1, 1))->capacity_kw, 13000, 17000));
			for (int i = 0; i < 20; i++) UpdatePlantsDaily();
			check("  a month without oil: nothing", net_of(at(1, 1))->capacity_kw == 0);
			GetObjectPlantState(Object::GetByTile(at(1, 1))).fuel = 100;
			UpdatePlantsDaily();
		}
		check("  powered", (UpdatePower(), _substations[Object::GetByTile(at(12, 1))->index.base()].powered));
		check("vent shaft in reach", build(MetroPowerBuilding::VentShaft, at(12, 9)));
		check("  fed", net_of(at(1, 1))->fed_vents.size() == 1 && _vents[Object::GetByTile(at(12, 9))->index.base()].grid);
		check("vent shaft out of reach", build(MetroPowerBuilding::VentShaft, at(12, 10)));
		check("  not fed", (UpdatePower(), !_vents[Object::GetByTile(at(12, 10))->index.base()].grid));
		check("a lone substation says nothing about its vent shaft", !says(at(12, 9), STR_METRO_POWER_NOT_CONNECTED));
		check("cut the line", line(at(7, 1), at(7, 1), true));
		check("  apart", !connected(at(1, 1), at(12, 1)));
		check("  the vent shaft lost the grid", !_vents[Object::GetByTile(at(12, 9))->index.base()].grid);
		check("mend it", line(at(3, 1), at(11, 1)));
		check("  connected", connected(at(1, 1), at(12, 1)));
		/* A building that takes the place of a pylon: a station and the like do not ask the grid. */
		auto build_over = [&](TileIndex t) {
			const uint8_t kept = _metro_power_lines[t.base()];
			_metro_power_lines.erase(t.base());
			bool ok = build(MetroPowerBuilding::VentShaft, t);
			_metro_power_lines[t.base()] = kept;
			ValidatePowerLines();
			return ok && !HasMetroPowerLine(t);
		};
		check("short spans", line(at(4, 5), at(6, 5)) && line(at(6, 5), at(7, 5)));
		check("  a building instead of the pylon", build_over(at(6, 5)));
		check("  the neighbours stay joined", GetSpanLength(at(4, 5), Axis::X, 1, owner) == 3);
		check("long spans", line(at(4, 7), at(10, 7)));
		check("  a building instead of the pylon", build_over(at(7, 7)));
		check("  the line is broken", GetSpanLength(at(4, 7), Axis::X, 1, owner) == 0 && HasMetroPowerLine(at(4, 7)) && HasMetroPowerLine(at(10, 7)));
		check("remove the plant", Command<Commands::LandscapeClear>::Do(exec, at(1, 1)).Succeeded());
		check("  no power", (UpdatePower(), !_substations[Object::GetByTile(at(12, 1))->index.base()].powered));
		check("  says that it is not connected", says(at(12, 1), STR_METRO_POWER_NOT_CONNECTED));
		clear();

		if (IsMetroPowerBuildingAvailable(MetroPowerBuilding::WindPlant)) {
			IConsolePrint(CC_DEFAULT, "--- priorities");
			build(MetroPowerBuilding::WindPlant, at(5, 5));
			build(MetroPowerBuilding::Substation, at(5, 6));
			for (int i = 0; i < 6; i++) build(MetroPowerBuilding::VentShaft, at(1 + i, 10));
			MetroPowerPlantState &first = GetObjectPlantState(Object::GetByTile(at(5, 5)));
			check(fmt::format("  the wind here gives {} kW, as shown before", GetPlantCapacityKw(first)), GetPlantCapacityKw(first) + 3 >= GetWindKw(at(5, 5)) && GetPlantCapacityKw(first) <= GetWindKw(at(5, 5)));
			first.output = 667; // 2001 kW.
			const PowerNetwork *net = net_of(at(5, 5));
			check("five of six vent shafts on 2000 kW", net != nullptr && net->vent_demand_kw == 2400 && net->supplied_kw == 2000);
			check("second wind farm beside it", build(MetroPowerBuilding::WindPlant, at(6, 5)));
			net = net_of(at(5, 5));
			check("  all six", net != nullptr && net->capacity_kw >= 2400 && net->supplied_kw == 2400);

			/* A battery: charges from what is left, feeds the shafts when the plants are gone, then runs dry. */
			auto battery = [&]() { return both([&](DoCommandFlags flags) { return Command<Commands::MetroBuildPowerBattery>::Do(flags, at(5, 6)); }); };
			check("battery", battery() && !battery());
			const uint32_t sub = Object::GetByTile(at(5, 6))->index.base();
			UpdatePower();
			check("  a look at the network does not charge it", _metro_power_batteries[sub] == 0);
			for (int i = 0; i < 100; i++) UpdatePower(METRO_POWER_UPDATE_TICKS);
			net = net_of(at(5, 6));
			const uint32_t left = net->capacity_kw - net->supplied_kw;
			check(fmt::format("  charged by the {} kW that are left", left), _metro_power_batteries[sub] == std::min(std::min(left, METRO_POWER_BATTERY_CHARGE_KW) * 100 * METRO_POWER_UPDATE_TICKS, METRO_POWER_BATTERY_MAX));
			for (int i = 0; i < 20000 && _metro_power_batteries[sub] < METRO_POWER_BATTERY_MAX - METRO_POWER_UPDATE_TICKS; i++) UpdatePower(METRO_POWER_UPDATE_TICKS);
			check("  full, not more", _metro_power_batteries[sub] <= METRO_POWER_BATTERY_MAX && _metro_power_batteries[sub] + METRO_POWER_UPDATE_TICKS >= METRO_POWER_BATTERY_MAX);
			for (int x : {5, 6}) Command<Commands::LandscapeClear>::Do(exec, at(x, 5));
			net = net_of(at(5, 6));
			check("  no plants: it feeds the shafts", net->supplied_kw == 2400 && net->battery_kw == 2400 && _substations[sub].powered);
			int updates = 0;
			for (; updates < 10000 && _substations[sub].powered; updates++) UpdatePower(METRO_POWER_UPDATE_TICKS);
			check(fmt::format("  for {} days", updates * METRO_POWER_UPDATE_TICKS / 74), IsInsideMM(updates * METRO_POWER_UPDATE_TICKS / 74, 32, 35));
			clear();
			check("  gone with the substation", !_metro_power_batteries.contains(sub));

			/* The same share for all tracks, then whole substations. */
			PowerNetwork test;
			test.substations = {0xFFFFFF01, 0xFFFFFF02, 0xFFFFFF03};
			auto share = [&](uint32_t supply, std::array<uint8_t, 3> want) {
				for (uint32_t s : test.substations) _substations[s].demand_kw = 1000;
				uint32_t avail = supply;
				FeedTracks(test, supply, avail);
				bool ok = true;
				uint32_t used = 0;
				for (size_t i = 0; i < 3; i++) {
					ok &= _substations[test.substations[i]].percent == want[i];
					used += 10 * want[i];
				}
				return ok && supply - avail == used;
			};
			check("three substations of 1000 kW on 3000 kW", share(3000, {100, 100, 100}));
			check("  2100 kW: 70 % each", share(2100, {70, 70, 70}));
			check("  1200 kW: 40 % each", share(1200, {40, 40, 40}));
			check("  1100 kW: the last one is cut off", share(1100, {55, 55, 0}));
			check("  500 kW: only the first", share(500, {50, 0, 0}));
			check("  300 kW: none", share(300, {0, 0, 0}));
			check("  nothing", share(0, {0, 0, 0}));
			for (uint32_t s : test.substations) _substations.erase(s);
		}
	}

	const CargoType oil = GetCargoTypeByLabel(CT_OIL);
	if (IsMetroPowerBuildingAvailable(MetroPowerBuilding::GasPlant) && IsValidCargoType(oil)) {
		IConsolePrint(CC_DEFAULT, "--- oil");
		check("two gas plants", build(MetroPowerBuilding::GasPlant, at(2, 2)) && build(MetroPowerBuilding::GasPlant, at(8, 2)));
		auto station = [&](int y) {
			CommandCost ret = Command<Commands::BuildRailStation>::Do(exec, at(5, y), RAILTYPE_RAIL, Axis::X, 1, 2, STAT_CLASS_DFLT, 0, StationID::Invalid(), true);
			if (ret.Failed()) IConsolePrint(CC_DEFAULT, "  no station, the rest is left out: {}", GetString(ret.GetErrorMessage()));
			return ret.Succeeded();
		};
		auto fuel = [&](int x) { return GetObjectPlantState(Object::GetByTile(at(x, 2))).fuel; };
		if (station(3) && station(14)) {
			const Station *near = Station::GetByTile(at(5, 3));
			const Station *far = Station::GetByTile(at(5, 14));
			check("station between them accepts oil", near->goods[oil].status.Test(GoodsEntry::State::Acceptance));
			MetroPowerOnCargoDelivered(near, oil, 41);
			check("  both get their share", fuel(2) + fuel(8) == 41 && fuel(2) >= 20 && fuel(8) >= 20);
			MetroPowerOnCargoDelivered(far, oil, 100);
			check("station far away brings nothing", fuel(2) + fuel(8) == 41 && !far->goods[oil].status.Test(GoodsEntry::State::Acceptance));
		}
		clear();
	}

	IConsolePrint(CC_DEFAULT, "--- a substation feeds all the joined track");
	/* The game updates the signals after every command of a player; between these it has to be done here. */
	auto clear_tile = [&](TileIndex t) {
		const bool done = Command<Commands::LandscapeClear>::Do(exec, t).Succeeded();
		UpdateSignalsInBuffer();
		return done;
	};
	for (bool tram : {false, true}) {
		RailType rt = INVALID_RAILTYPE;
		for (RailType r = RAILTYPE_BEGIN; r < RAILTYPE_END && rt == INVALID_RAILTYPE; r = static_cast<RailType>(r + 1)) {
			if (GetRailTypeInfo(r)->flags.Test(RailTypeFlag::Catenary) && HasRailTypeAvail(company, r)) rt = r;
		}
		if (tram ? !HasRoadTypeAvail(company, ROADTYPE_METRO_TRAM) : rt == INVALID_RAILTYPE) {
			IConsolePrint(CC_DEFAULT, "  no {} yet", tram ? "trams" : "electrified rail");
			continue;
		}
		auto track = [&](TileIndex t) {
			const bool done = tram ? Command<Commands::BuildRoad>::Do(exec, t, ROAD_X, ROADTYPE_METRO_TRAM, {}, TownID::Invalid(), BuildRoadFlags::None).Succeeded() :
					Command<Commands::BuildRail>::Do(exec, t, rt, TRACK_X, BuildRailTrackFlags{}).Succeeded();
			UpdateSignalsInBuffer();
			return done;
		};
		auto fed = [&](int x, int y) { UpdateSignalsInBuffer(); UpdatePower(); return MetroPowerIsTrackFed(at(x, y), company, tram); };
		bool ok = true;
		for (int x = 0; x < SIZE; x++) ok &= track(at(x, 9)) && track(at(x, 12));
		check(fmt::format("two {} lines", tram ? "tram" : "rail"), ok);
		check("  no power without a substation", !fed(0, 9) && !fed(17, 9));
		check("  a substation that reaches one end of the first", build(MetroPowerBuilding::Substation, at(0, 2)));
		check("  no power without a plant", !fed(0, 9) && !fed(17, 9));
		check("  wind farm", build(MetroPowerBuilding::WindPlant, at(1, 2)));
		check("  the whole first line has power", fed(0, 9) && fed(8, 9) && fed(9, 9) && fed(17, 9));
		check("  the second has none", !fed(0, 12) && !fed(17, 12));
		check("  cut", clear_tile(at(12, 9)));
		check("  power up to the cut only", fed(11, 9) && !fed(13, 9) && !fed(17, 9));
		check("  mended", track(at(12, 9)) && fed(17, 9));
		ok = true;
		for (int x = 10; x <= 13; x++) ok &= clear_tile(at(x, 9));
		check("  a gap", ok && fed(3, 9) && !fed(10, 9));
		check("  a bridge over it", Command<Commands::BuildBridge>::Do(exec, at(13, 9), at(10, 9), tram ? TransportType::Road : TransportType::Rail, 0, tram ? static_cast<uint8_t>(ROADTYPE_METRO_TRAM) : static_cast<uint8_t>(rt), BuildBridgeFlags::None).Succeeded());
		check("  a road across", Command<Commands::BuildRoad>::Do(exec, at(9, 9), ROAD_Y, ROADTYPE_ROAD, {}, TownID::Invalid(), BuildRoadFlags::None).Succeeded());
		if (!tram) {
			ok = clear_tile(at(14, 9)) && clear_tile(at(15, 9));
			check("  a station", ok && Command<Commands::BuildRailStation>::Do(exec, at(14, 9), rt, Axis::X, 1, 2, STAT_CLASS_DFLT, 0, NEW_STATION, false).Succeeded());
		}
		check("  a substation at the first end only", clear_tile(at(0, 2)) && build(MetroPowerBuilding::Substation, at(0, 1)) && build(MetroPowerBuilding::WindPlant, at(1, 1)));
		check("  power over all of them", fed(0, 9) && fed(9, 9) && fed(10, 9) && fed(13, 9) && fed(15, 9) && fed(17, 9));
		check("  a dead substation next to the far end", build(MetroPowerBuilding::Substation, at(17, 7)));
		check("  takes no power away", fed(17, 9) && !fed(17, 12));
		for (int x = 0; x < SIZE; x++) {
			if (!IsTileType(at(x, 9), TileType::Clear)) clear_tile(at(x, 9));
			clear_tile(at(x, 12));
		}
		clear();
	}

	IConsolePrint(CC_DEFAULT, "--- dams");
	check("no dam on dry land", !build(MetroPowerBuilding::HydroDam, at(3, 3)));

	/* A coal power station that feeds two networks. */
	IndustryType coal_station = IT_INVALID;
	for (IndustryType type = 0; type < NEW_INDUSTRYOFFSET; type++) {
		if (type == METRO_VANILLA_POWER_STATION && GetIndustrySpec(type)->enabled) coal_station = type;
	}
	if (coal_station != IT_INVALID) {
		IConsolePrint(CC_DEFAULT, "--- coal power station");
		CommandCost ret = Command<Commands::BuildIndustry>::Do(exec, at(7, 7), coal_station, 0, true, 1);
		/* Its layout may leave the corner free: look for a row of its own tiles. */
		TileIndex found = INVALID_TILE;
		for (TileIndex t : square) {
			if (found == INVALID_TILE && IsTileType(t, TileType::Industry)) found = t;
		}
		if (found == INVALID_TILE) {
			IConsolePrint(CC_DEFAULT, "  left out{}{}", ret.Failed() ? ": " : "", ret.Failed() ? GetString(ret.GetErrorMessage()) : std::string{});
		} else {
			const Industry *ind = Industry::GetByTile(found);
			const uint32_t id = ind->index.base();
			const int row = TileY(found) - TileY(origin);
			auto state = [&]() -> MetroPowerPlantState & { return GetIndustryPlantState(Industry::Get(id)); };
			const int x = TileX(ind->location.tile) - TileX(origin), y = TileY(ind->location.tile) - TileY(origin);
			auto is_station = [&](int cx, int cy) { return IsTileType(at(cx, cy), TileType::Industry); };
			int west = TileX(found) - TileX(origin), east = west;
			while (is_station(west - 1, row)) west--;
			while (is_station(east + 1, row)) east++;
			check(fmt::format("station at {}, {}", x, y), west > 3 && east < SIZE - 4);
			for (int side : {0, 1}) {
				int sub = side == 0 ? 0 : SIZE - 1;
				check(side == 0 ? "network on the left" : "network on the right", build(MetroPowerBuilding::Substation, at(sub, row)) && build(MetroPowerBuilding::VentShaft, at(sub, row + 2)) &&
						(side == 0 ? line(at(1, row), at(west - 1, row)) : line(at(east + 1, row), at(SIZE - 2, row))));
			}
			const TileIndex left = at(0, row), right = at(SIZE - 1, row);
			check("  they stay apart", (UpdatePower(), GetNetworkAt(left) >= 0 && GetNetworkAt(right) >= 0 && (GetNetworkAt(left) == GetNetworkAt(right) || _industry_networks[id] == 2)));
			check("  no coal, no power", net_of(left)->capacity_kw == 0 && state().used_kw == 0);
			state().fuel = 100;
			state().output = 1000;
			UpdatePower();
			const uint networks = _industry_networks[id];
			check("  coal: each gets its share", net_of(left)->capacity_kw == METRO_POWER_COAL_STATION_KW / networks && net_of(right)->capacity_kw == METRO_POWER_COAL_STATION_KW / networks);
			check(fmt::format("  coal is burnt for both ({} kW)", state().used_kw), IsInsideMM(state().used_kw, 798, 801));
			line(at(SIZE - 2, row), at(east + 1, row), true);
			UpdatePower();
			check(fmt::format("  the right one is cut off ({} kW)", state().used_kw), IsInsideMM(state().used_kw, 399, 401) && net_of(left)->capacity_kw == METRO_POWER_COAL_STATION_KW);
			line(at(west - 1, row), at(1, row), true);
			UpdatePower();
			check("  nobody left: no coal is burnt", state().used_kw == 0);
			const uint32_t before = state().fuel;
			for (int i = 0; i < 60; i++) UpdatePlantsDaily();
			check("  the stock stays", state().fuel == before);
			line(at(1, row), at(west - 1, row));
			UpdatePower();
			check("  joined again", net_of(left)->capacity_kw == METRO_POWER_COAL_STATION_KW);
			delete Industry::Get(id);
			UpdatePower();
			check("  the station is closed: no power, no crash", net_of(left)->capacity_kw == 0 && FindPlantState(1, id) != nullptr);
			UpdatePlantsDaily();
			check("  its state is forgotten", FindPlantState(1, id) == nullptr);
			clear();
		}
	}

	/* The company is bought by another one. */
	for (const Company *other : Company::Iterate()) {
		if (other->index == company || std::ranges::any_of(_metro_power_lines, [&](const auto &l) { return LineOwner(l.second) == other->index.base(); })) continue;
		IConsolePrint(CC_DEFAULT, "--- sale of the company");
		line(at(1, 1), at(9, 1));
		const std::map<uint32_t, uint8_t> kept = _metro_power_lines;
		MetroPowerChangeOwner(company, other->index);
		check("the lines belong to the buyer", LineOwner(_metro_power_lines[at(1, 1).base()]) == other->index.base() && GetSpanLength(at(1, 1), Axis::X, 1, other->index.base()) > 0);
		MetroPowerChangeOwner(other->index, company);
		check("  and back", _metro_power_lines == kept);
		clear();
		break;
	}

	IConsolePrint(CC_DEFAULT, "--- random lines");
	uint32_t seed = 12345;
	auto rnd = [&](uint n) {
		seed = seed * 1103515245 + 12345;
		return static_cast<int>((seed >> 16) % n);
	};
	uint bad_price = 0, bad_span = 0, bad_join = 0, bad_remove = 0, bad_pylon = 0, built = 0;
	for (int round = 0; round < 40; round++) {
		for (int i = rnd(6); i > 0; i--) Command<Commands::MetroBuildPowerObject>::Do(exec, at(rnd(SIZE), rnd(SIZE)), to_underlying(MetroPowerBuilding::VentShaft));
		for (int step = 0; step < 40; step++) {
			int x = rnd(SIZE), y = rnd(SIZE), end = rnd(SIZE);
			bool along_x = rnd(2) == 0;
			bool remove = rnd(4) == 0;
			TileIndex a = at(x, y), b = along_x ? at(end, y) : at(x, end);
			CommandCost test = Command<Commands::MetroBuildPowerLine>::Do({}, b, a, remove);
			CommandCost done = Command<Commands::MetroBuildPowerLine>::Do(exec, b, a, remove);
			if (test.Succeeded() != done.Succeeded() || (test.Succeeded() && test.GetCost() != done.GetCost())) bad_price++;
			if (done.Succeeded()) built++;
			if (remove) {
				for (TileIndex t : TileArea(a, b)) {
					int behind;
					if (HasMetroPowerLine(t) || GetSpanAbove(t, along_x ? Axis::X : Axis::Y, owner, behind) != 0) bad_remove++;
				}
			} else if (done.Succeeded()) {
				/* Walk from the first pylon to the last one. */
				std::vector<TileIndex> row;
				for (int k = 0; k <= std::abs(end - (along_x ? x : y)); k++) {
					TileIndex t = along_x ? at(std::min(x, end) + k, y) : at(x, std::min(y, end) + k);
					if (HasMetroPowerLine(t)) row.push_back(t);
				}
				for (size_t k = 1; k < row.size(); k++) {
					uint d = DistanceManhattan(row[k - 1], row[k]);
					if (d > 1 && GetSpanLength(row[k - 1], along_x ? Axis::X : Axis::Y, 1, owner) != static_cast<int>(d)) bad_join++;
				}
			}
			for (const auto &[t, value] : _metro_power_lines) {
				if (LineOwner(value) != owner || !square.Contains(TileIndex{t})) continue;
				if (CheckPowerLineTile(TileIndex{t}).Failed()) bad_pylon++;
				for (Axis axis : {Axis::X, Axis::Y}) {
					if ((value & SpanBit(axis)) != 0 && FindPylon(TileIndex{t}, axis, 1, owner) < 2) bad_span++;
				}
			}
		}
		RebuildNetworks();
		clear();
	}
	check(fmt::format("price of the test run ({} lines, {} bad)", built, bad_price), bad_price == 0);
	check(fmt::format("every span ends on a pylon ({} bad)", bad_span), bad_span == 0);
	check(fmt::format("the pylons of a new line are joined ({} bad)", bad_join), bad_join == 0);
	check(fmt::format("nothing is left where a line was removed ({} bad)", bad_remove), bad_remove == 0);
	check(fmt::format("no pylon on a building ({} bad)", bad_pylon), bad_pylon == 0);

	Command<Commands::MetroSetPowerPriority>::Do(exec, old_priority);
	Company::Get(company)->money = old_money;
	cur_company.Restore();
	UpdatePower();
	IConsolePrint(failed == 0 ? CC_INFO : CC_ERROR, "Power self test: {} passed, {} failed.", passed, failed);
}

bool ConMetroPower(std::span<std::string_view> argv)
{
	if (argv.empty()) {
		IConsolePrint(CC_HELP, "Metro mod power grid. Usage: metro_power status | networks | sections | build <0-6> <x> <y> | battery <x> <y> [percent] | damsites | place <x> <y> | line <x1> <y1> <x2> <y2> | fuel <x> <y> <amount> | fuel all <amount> | stations | trains | priority vents|tracks | testtrain <x> <y> [maglev] | testtram <x> <y> [plain] | network <x> <y> | selftest | damtest | towntest");
		IConsolePrint(CC_HELP, "  build: 0 substation, 1 gas, 2 nuclear, 3 solar, 4 wind, 5 vent shaft, 6 dam; fuel: add fuel to the plant or power station at the tile. Console builds are for tests: no money check.");
		return true;
	}
	std::string_view cmd = argv.size() > 1 ? argv[1] : "status";
	auto arg = [&](size_t i) { return i < argv.size() ? ParseInteger<uint>(argv[i]) : std::nullopt; };

	if (cmd == "status" || cmd == "networks") {
		UpdatePower();
		IConsolePrint(CC_INFO, "lines={} plants={} networks={} trains with less power={} setting trains_need_grid={}", _metro_power_lines.size(), _metro_power_plants.size(),
				_networks.size(), _train_power_percent.size(), _settings_game.vehicle.metro_trains_need_grid ? "on" : "off");
		for (size_t n = 0; n < _networks.size(); n++) {
			const PowerNetwork &net = _networks[n];
			IConsolePrint(CC_DEFAULT, "#{} company {}: lines {}, plants {}, power stations {}, substations {}, vents {}; capacity {} kW of {}, vents {} kW, tracks {} kW, fed {} kW{}",
					n, net.owner.base(), net.line_tiles, net.plants.size(), net.industries.size(), net.substations.size(), net.fed_vents.size(),
					net.capacity_kw, net.nominal_kw, net.vent_demand_kw, net.track_demand_kw, net.supplied_kw, IsTracksFirst(net.owner) ? ", tracks first" : "");
			for (uint32_t object : net.substations) {
				const SubstationState &state = _substations[object];
				auto it = _metro_power_batteries.find(object);
				IConsolePrint(CC_DEFAULT, "   substation {}: {} kW of {} %, all trains {} kW, battery {} %", object, state.demand_kw, state.percent, state.peak_kw, it == _metro_power_batteries.end() ? -1 : static_cast<int>(static_cast<uint64_t>(it->second) * 100 / METRO_POWER_BATTERY_MAX));
			}
			std::string where;
			for (const auto *list : {&net.plants, &net.substations, &net.vents}) {
				for (uint32_t object : *list) {
					TileIndex t = Object::Get(object)->location.tile;
					where += fmt::format(" {}@({},{})", GetString(GetMetroPowerBuildingName(GetBuilding(Object::Get(object)))), TileX(t), TileY(t));
				}
			}
			if (!where.empty()) IConsolePrint(CC_DEFAULT, "   {}", where);
		}
		return true;
	}
	if (cmd == "sections") {
		UpdatePower();
		const auto start = std::chrono::steady_clock::now();
		for (int i = 0; i < 100; i++) FindTrackSections();
		const auto us = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - start).count() / 100;
		IConsolePrint(CC_DEFAULT, "{} track tiles in {} joined sections, found in {} us", _track_sections.size(), _section_substations.size(), us);
		return true;
	}
	if (cmd == "stations") {
		UpdatePower();
		for (const Industry *i : Industry::Iterate()) {
			if (!IsMetroPowerStationIndustry(i)) continue;
			const MetroPowerPlantState *state = FindPlantState(1, i->index.base());
			IConsolePrint(CC_DEFAULT, "power station {} at ({}, {}) size {}x{}: coal {}, output {} kW, networks {}", i->index, TileX(i->location.tile), TileY(i->location.tile),
					i->location.w, i->location.h, state == nullptr ? 0 : state->fuel, state == nullptr ? 0 : GetPlantCapacityKw(*state),
					_industry_networks.contains(i->index.base()) ? _industry_networks[i->index.base()] : 0);
		}
		return true;
	}
	if (cmd == "trains") {
		UpdatePower();
		for (const Train *front : Train::Iterate()) {
			if (!front->IsFrontEngine()) continue;
			bool electric = false;
			for (const Train *u = front; u != nullptr; u = u->Next()) electric |= GetPartPower(u) > 0 && NeedsGrid(u);
			if (!electric) continue;
			IConsolePrint(CC_DEFAULT, "train {} (company {}): {}% power, speed {}, tile ({}, {}){}", front->index, front->owner.base(), MetroPowerGetTrainPowerPercent(front),
					front->cur_speed, TileX(front->tile), TileY(front->tile), front->vehstatus.Test(VehState::Crashed) ? ", crashed" : "");
		}
		for (const RoadVehicle *v : RoadVehicle::Iterate()) {
			if (!v->IsFrontEngine() || !TramNeedsGrid(v)) continue;
			IConsolePrint(CC_DEFAULT, "tram {} (company {}): {}% power, speed {}, tile ({}, {}), {} hp", v->index, v->owner.base(), MetroPowerGetTrainPowerPercent(v), v->cur_speed, TileX(v->tile), TileY(v->tile), GetTramPower(v));
		}
		return true;
	}

	CompanyID company = GetConsoleCompany();
	if (company == CompanyID::Invalid()) {
		IConsolePrint(CC_ERROR, "No company.");
		return true;
	}
	if (cmd == "selftest") {
		RunPowerSelfTest();
		return true;
	}
	if (cmd == "convert") {
		/* For tests: what loading a savegame from before version 4 does. */
		MetroPowerConvertBeforeV4();
		MetroPowerConvertBeforeV5();
		IConsolePrint(CC_INFO, "Maglev needs the grid: {}, trams: {}", _settings_game.vehicle.metro_maglev_needs_grid ? "yes" : "no", _settings_game.vehicle.metro_trams_need_grid ? "yes" : "no");
		return true;
	}
	if (cmd == "towntest") {
		RunTownSelfTest();
		return true;
	}
	if (cmd == "damtest") {
		RunDamSelfTest();
		return true;
	}
	if (cmd == "network" && argv.size() > 3) {
		/* For tests: the window of the building on the tile. */
		auto x = arg(2), y = arg(3);
		if (x && y && *x < Map::SizeX() && *y < Map::SizeY()) MetroPowerClickTile(TileXY(*x, *y));
		return true;
	}
	if (cmd == "window") {
		ShowMetroPowerToolbar();
		return true;
	}
	if (cmd == "build" && argv.size() > 4) {
		auto type = arg(2), x = arg(3), y = arg(4);
		if (!type.has_value() || *type >= METRO_POWER_BUILDING_COUNT || !x.has_value() || !y.has_value() || *x >= Map::SizeX() || *y >= Map::SizeY()) {
			IConsolePrint(CC_ERROR, "Invalid arguments.");
			return true;
		}
		Backup<CompanyID> cur_company(_current_company, company, FILE_LINE);
		CommandCost ret = Command<Commands::MetroBuildPowerObject>::Do(DoCommandFlags{DoCommandFlag::Execute, DoCommandFlag::Bankrupt}, TileXY(*x, *y), static_cast<uint8_t>(*type));
		cur_company.Restore();
		PrintConsoleResult(ret);
		return true;
	}
	if (cmd == "battery" && argv.size() > 3) {
		auto x = arg(2), y = arg(3), percent = arg(4);
		if (!x || !y || *x >= Map::SizeX() || *y >= Map::SizeY()) {
			IConsolePrint(CC_ERROR, "Invalid arguments.");
			return true;
		}
		Backup<CompanyID> cur_company(_current_company, company, FILE_LINE);
		PrintConsoleResult(Command<Commands::MetroBuildPowerBattery>::Do(DoCommandFlags{DoCommandFlag::Execute, DoCommandFlag::Bankrupt}, TileXY(*x, *y)));
		cur_company.Restore();
		const Object *o = GetPowerObjectAt(TileXY(*x, *y));
		if (o == nullptr) return true;
		auto it = _metro_power_batteries.find(o->index.base());
		if (it == _metro_power_batteries.end()) return true;
		if (percent) it->second = METRO_POWER_BATTERY_MAX / 100 * std::min(*percent, 100U);
		IConsolePrint(CC_INFO, "charge {} %", static_cast<uint64_t>(it->second) * 100 / METRO_POWER_BATTERY_MAX);
		return true;
	}
	if (cmd == "damsites") {
		uint sites = 0;
		for (TileIndex t(0); t < Map::Size(); t++) {
			DiagDirection lower;
			if (!IsValidTile(t) || !GetDamSite(t, lower)) continue;
			if (++sites <= 30) IConsolePrint(CC_DEFAULT, "({}, {}) falls to {}: {} kW", TileX(t), TileY(t), to_underlying(lower), GetHydroKw(t, lower));
		}
		IConsolePrint(CC_INFO, "{} places for a dam.", sites);
		return true;
	}
	if (cmd == "place" && argv.size() > 3) {
		auto x = arg(2), y = arg(3);
		if (!x || !y || *x >= Map::MaxX() || *y >= Map::MaxY()) {
			IConsolePrint(CC_ERROR, "Invalid arguments.");
			return true;
		}
		for (MetroPowerBuilding b : {MetroPowerBuilding::WindPlant, MetroPowerBuilding::HydroDam}) IConsolePrint(CC_INFO, "{}", MetroPowerGetPlaceText(b, TileXY(*x, *y)));
		return true;
	}
	if ((cmd == "line" || cmd == "removeline") && argv.size() > 5) {
		auto x1 = arg(2), y1 = arg(3), x2 = arg(4), y2 = arg(5);
		if (!x1 || !y1 || !x2 || !y2 || *x1 >= Map::SizeX() || *x2 >= Map::SizeX() || *y1 >= Map::SizeY() || *y2 >= Map::SizeY()) {
			IConsolePrint(CC_ERROR, "Invalid arguments.");
			return true;
		}
		Backup<CompanyID> cur_company(_current_company, company, FILE_LINE);
		CommandCost ret = Command<Commands::MetroBuildPowerLine>::Do(DoCommandFlags{DoCommandFlag::Execute, DoCommandFlag::Bankrupt}, TileXY(*x2, *y2), TileXY(*x1, *y1), cmd == "removeline");
		cur_company.Restore();
		PrintConsoleResult(ret);
		return true;
	}
	if (cmd == "priority" && argv.size() > 2) {
		Backup<CompanyID> cur_company(_current_company, company, FILE_LINE);
		PrintConsoleResult(Command<Commands::MetroSetPowerPriority>::Do(DoCommandFlag::Execute, argv[2] == "tracks"));
		cur_company.Restore();
		return true;
	}
	if (cmd == "testtram" && argv.size() > 3) {
		/* For tests: 30 tiles of tram track along X from (x, y), a depot at x-1 and a running tram. */
		auto x = ParseInteger<uint>(argv[2]), y = ParseInteger<uint>(argv[3]);
		if (!x.has_value() || !y.has_value() || *x < 2 || *x + 31 > Map::MaxX() || *y > Map::MaxY()) return false;
		const RoadType type = argv.size() > 4 && argv[4] == "plain" ? ROADTYPE_TRAM : ROADTYPE_METRO_TRAM;
		TileIndex a = TileXY(*x, *y), b = TileXY(*x + 29, *y), depot = TileXY(*x - 1, *y);
		EngineID engine = EngineID::Invalid();
		for (const Engine *e : Engine::IterateType(VehicleType::Road)) {
			if (e->info.misc_flags.Test(EngineMiscFlag::RoadIsTram) && IsEngineBuildable(e->index, VehicleType::Road, company)) engine = e->index;
		}
		if (engine == EngineID::Invalid()) {
			IConsolePrint(CC_ERROR, "No tram for sale.");
			return true;
		}
		Backup<CompanyID> cur_company(_current_company, company, FILE_LINE);
		DoCommandFlags exec{DoCommandFlag::Execute, DoCommandFlag::Bankrupt};
		CommandCost ret = Command<Commands::BuildRoadLong>::Do(exec, b, a, type, Axis::X, DisallowedRoadDirections{}, false, false, false);
		if (ret.Succeeded()) ret = Command<Commands::BuildRoadDepot>::Do(exec, depot, type, DiagDirection::SW);
		if (ret.Succeeded()) ret = Command<Commands::BuildVehicle>::Do(DoCommandFlag::Execute, depot, engine, true, INVALID_CARGO, ClientID::Invalid);
		if (ret.Succeeded()) {
			auto vehicle = ret.GetResultData<VehicleID>();
			if (vehicle.has_value()) ret = Command<Commands::StartStopVehicle>::Do(DoCommandFlag::Execute, *vehicle, false);
		}
		cur_company.Restore();
		if (ret.Failed()) {
			IConsolePrint(CC_ERROR, "Failed: {}", GetString(ret.GetErrorMessage()));
		} else {
			IConsolePrint(CC_INFO, "Tram started on ({}, {})..({}, {}).", *x, *y, *x + 29, *y);
		}
		return true;
	}
	if (cmd == "testtrain" && argv.size() > 3) {
		/* For tests: a straight electrified track of 30 tiles going +x from (x, y), a depot at its west end and a running electric engine. */
		auto x = arg(2), y = arg(3);
		if (!x || !y || *x < 2 || *x + 32 >= Map::SizeX() || *y >= Map::SizeY()) {
			IConsolePrint(CC_ERROR, "Invalid arguments.");
			return true;
		}
		const bool maglev = argv.size() > 4 && argv[4] == "maglev";
		auto is_wanted = [maglev](RailType r) { return GetRailTypeInfo(r)->flags.Test(RailTypeFlag::Catenary) != maglev && (!maglev || GetRailTypeInfo(r)->acceleration_type == VehicleAccelerationModel::Maglev); };
		RailType rt = INVALID_RAILTYPE;
		for (RailType r = RAILTYPE_BEGIN; r < RAILTYPE_END; r = static_cast<RailType>(r + 1)) {
			if (is_wanted(r) && HasRailTypeAvail(company, r)) {
				rt = r;
				break;
			}
		}
		const Engine *engine = nullptr;
		for (const Engine *e : Engine::IterateType(VehicleType::Train)) {
			if (!IsEngineBuildable(e->index, VehicleType::Train, company) || e->VehInfo<RailVehicleInfo>().power == 0) continue;
			RailTypes types = e->VehInfo<RailVehicleInfo>().railtypes;
			if (types.None() || !types.Test(rt)) continue;
			bool catenary = true;
			for (RailType r : types) catenary &= is_wanted(r);
			if (catenary) {
				engine = e;
				break;
			}
		}
		if (rt == INVALID_RAILTYPE || engine == nullptr) {
			IConsolePrint(CC_ERROR, "No electrified rail type or electric engine available this year.");
			return true;
		}
		Backup<CompanyID> cur_company(_current_company, company, FILE_LINE);
		/* Look for a free row (no roads or other obstacles) from y southwards. */
		CommandCost ret = CMD_ERROR;
		uint ty = *y;
		for (; ty < Map::SizeY() - 1 && ty < *y + 60; ty++) {
			DoCommandFlags test{DoCommandFlag::Bankrupt};
			if (Command<Commands::BuildRailLong>::Do(test, TileXY(*x + 29, ty), TileXY(*x, ty), rt, TRACK_X, BuildRailTrackFlags{}, true).Failed()) continue;
			if (Command<Commands::BuildRailDepot>::Do(test, TileXY(*x - 1, ty), rt, DiagDirection::SW).Failed()) continue;
			ret = CommandCost();
			break;
		}
		TileIndex start = TileXY(*x, ty);
		TileIndex depot = TileXY(*x - 1, ty);
		if (ret.Succeeded()) ret = Command<Commands::BuildRailLong>::Do(DoCommandFlags{DoCommandFlag::Execute, DoCommandFlag::Bankrupt}, TileXY(*x + 29, ty), start, rt, TRACK_X, BuildRailTrackFlags{}, true);
		if (ret.Succeeded()) ret = Command<Commands::BuildRailDepot>::Do(DoCommandFlags{DoCommandFlag::Execute, DoCommandFlag::Bankrupt}, depot, rt, DiagDirection::SW);
		std::optional<VehicleID> vehicle;
		if (ret.Succeeded()) {
			ret = Command<Commands::BuildVehicle>::Do(DoCommandFlag::Execute, depot, engine->index, true, INVALID_CARGO, ClientID::Invalid);
			vehicle = ret.GetResultData<VehicleID>();
		}
		if (ret.Succeeded() && vehicle.has_value()) ret = Command<Commands::StartStopVehicle>::Do(DoCommandFlag::Execute, *vehicle, false);
		cur_company.Restore();
		if (ret.Failed()) {
			PrintConsoleResult(ret);
		} else {
			IConsolePrint(CC_INFO, "Train {} ({}) started on track ({}, {})..({}, {}).", vehicle.value_or(VehicleID::Invalid()), GetString(STR_ENGINE_NAME, engine->index), *x, ty, *x + 29, ty);
		}
		return true;
	}
	if (cmd == "fuel" && argv.size() == 4 && argv[2] == "all") {
		auto amount = arg(3);
		uint count = 0;
		for (const Object *o : Object::Iterate()) {
			if (!IsMetroPowerObject(o->type) || GetBuildingSpec(GetBuilding(o)).role != MetroPowerRole::Plant || GetTileOwner(o->location.tile) != company) continue;
			MetroPowerPlantState &state = GetObjectPlantState(o);
			state.fuel = std::min<uint32_t>(state.fuel + amount.value_or(0), METRO_POWER_FUEL_STOCK_MAX);
			state.output = 1000;
			count++;
		}
		IConsolePrint(CC_INFO, "Fuel added to {} plants.", count);
		return true;
	}
	if (cmd == "fuel" && argv.size() > 4) {
		auto x = arg(2), y = arg(3), amount = arg(4);
		if (!x || !y || !amount || *x >= Map::SizeX() || *y >= Map::SizeY()) {
			IConsolePrint(CC_ERROR, "Invalid arguments.");
			return true;
		}
		TileIndex tile = TileXY(*x, *y);
		MetroPowerPlantState *state = nullptr;
		if (const Object *o = GetPowerObjectAt(tile); o != nullptr && GetBuildingSpec(GetBuilding(o)).role == MetroPowerRole::Plant) state = &GetObjectPlantState(o);
		if (IsTileType(tile, TileType::Industry) && IsMetroPowerStationIndustry(Industry::GetByTile(tile))) state = &GetIndustryPlantState(Industry::GetByTile(tile));
		if (state == nullptr) {
			IConsolePrint(CC_ERROR, "No plant at that tile.");
			return true;
		}
		state->fuel = std::min<uint32_t>(state->fuel + *amount, METRO_POWER_FUEL_STOCK_MAX);
		state->output = 1000;
		IConsolePrint(CC_INFO, "Fuel in stock: {}.", state->fuel);
		return true;
	}
	IConsolePrint(CC_ERROR, "Unknown subcommand.");
	return true;
}
