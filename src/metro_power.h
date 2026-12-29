/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file metro_power.h Metro mod: power grid — plants, power lines, substations, electric trains, vent shafts and blackouts. */

#ifndef METRO_POWER_H
#define METRO_POWER_H

#include "cargo_type.h"
#include "tilearea_type.h"
#include "company_type.h"
#include "economy_type.h"
#include "industry_type.h"
#include "object_type.h"
#include "rail_type.h"
#include "station_type.h"
#include "strings_type.h"
#include "tile_type.h"

#include <map>
#include <span>
#include <string>
#include <string_view>
#include <vector>

struct TileInfo;
struct Vehicle;
struct Industry;
struct Station;

/** Buildings of the grid the player can build. Data: table/metro_power_tables.h. */
enum class MetroPowerBuilding : uint8_t {
	Substation,
	GasPlant,
	NuclearPlant,
	SolarPlant,
	WindPlant,
	VentShaft,
	HydroDam,
	End,
};

static constexpr uint METRO_POWER_BUILDING_COUNT = static_cast<uint>(MetroPowerBuilding::End);

/** What a building is in the grid. */
enum class MetroPowerRole : uint8_t {
	Plant,      ///< Produces power.
	Substation, ///< Feeds tracks and vent shafts around it.
	Vent,       ///< Consumes power (metro ventilation).
};

/** Saved state of a power plant: a grid object or a vanilla power station industry (MTPP chunk). */
struct MetroPowerPlantState {
	uint8_t kind = 0;            ///< 0 = object (#id is an ObjectID), 1 = industry (#id is an IndustryID).
	uint32_t id = 0;             ///< Object or industry index.
	uint32_t fuel = 0;           ///< Fuel in stock.
	uint16_t output = 1000;      ///< Output in 1/1000 of nominal; falls without fuel.
	uint32_t burn_progress = 0;  ///< Fuel burnt but not yet taken from the stock, in 1/(30*1000) units.
	uint32_t used_kw = 0;        ///< Power taken from the plant at the last update (decides the fuel burnt).
};

/** Saved per-company state of the grid (MTPC chunk). */
struct MetroPowerCompanyState {
	uint8_t company = 0;      ///< Company index.
	bool tracks_first = false; ///< Blackout priority swapped: tracks are fed before the ventilation.
	uint16_t blackout_days = 0;           ///< Days with a blackout this year.
	uint16_t blackout_days_last_year = 0;
};

/** What the last power update has given a train or a vent shaft; saved, so that all clients of a network game go on with the same (MTPR chunk). */
struct MetroPowerRuntimeRecord {
	uint8_t kind = 0;   ///< 0 = train, 1 = vent shaft.
	uint32_t id = 0;
	uint8_t value = 0;  ///< Train: power in percent. Vent shaft: 1 = grid, 2 = diesel.
};
std::vector<MetroPowerRuntimeRecord> MetroPowerGetRuntime();
void MetroPowerSetLoadedRuntime(std::vector<MetroPowerRuntimeRecord> &&records);

/** The whole grid of a company in numbers, for the texts of the AI. */
struct MetroPowerCompanyInfo {
	uint32_t capacity_kw = 0;
	uint32_t demand_kw = 0;
	uint substations = 0;
	uint substations_off = 0;
	uint trains_unpowered = 0;
	uint blackout_days = 0;
	uint blackout_days_last_year = 0;
};
MetroPowerCompanyInfo MetroPowerGetCompanyInfo(CompanyID company);

/**
 * Pylons of the power lines: tile -> owner (bits 0..3) and spans. Pylons on neighbour tiles are always joined; a span
 * bit joins the pylon with the next one of the owner up to METRO_POWER_LINE_MAX_SPAN tiles away towards +X or +Y.
 */
extern std::map<uint32_t, uint8_t> _metro_power_lines;
static constexpr uint8_t METRO_POWER_LINE_OWNER_MASK = 0x0F;
static constexpr uint8_t METRO_POWER_LINE_SPAN_X = 0x10;
static constexpr uint8_t METRO_POWER_LINE_SPAN_Y = 0x20;
extern std::vector<MetroPowerPlantState> _metro_power_plants;       ///< Plants with a state.
extern std::map<uint8_t, MetroPowerCompanyState> _metro_power_companies;
extern std::map<uint32_t, uint32_t> _metro_power_batteries;         ///< Substations with a battery -> its charge in kW * ticks.

void MetroPowerReset();
void MetroPowerAfterLoad();
void MetroPowerThinOutLines();
void MetroPowerConvertBeforeV4();
void MetroPowerConvertBeforeV5();
void MetroPowerMarkDirty();
void MetroPowerChangeOwner(Owner old_owner, Owner new_owner);

/* Buildings. */
bool IsMetroPowerObject(ObjectType type);
MetroPowerBuilding GetMetroPowerBuildingOfObject(ObjectType type);
StringID GetMetroPowerBuildingName(MetroPowerBuilding building);
Money GetMetroPowerBuildingCost(MetroPowerBuilding building);
bool IsMetroPowerBuildingAvailable(MetroPowerBuilding building);
int32_t GetMetroPowerBuildingIntroYear(MetroPowerBuilding building);
uint32_t GetMetroPowerBuildingPowerKw(MetroPowerBuilding building);
Money GetMetroPowerLineCost();
Money GetMetroPowerBatteryCost();
bool CanBuildMetroPowerBattery(TileIndex tile);
bool IsMetroPowerPlaceDependent(MetroPowerBuilding building);
std::string MetroPowerGetPlaceText(MetroPowerBuilding building, TileIndex tile);
bool MetroPowerClickTile(TileIndex tile);
bool MetroPowerAddAcceptedCargo(TileIndex tile, CargoArray &acceptance, CargoTypes &always_accepted);
bool HasMetroPowerLine(TileIndex tile);
void MetroPowerOnObjectRemoved(uint32_t object);
bool MetroPowerTownHasPower(const struct Town *t);
uint MetroPowerAdjustGrowthRate(const struct Town *t, uint rate);

/* Fuel deliveries. */
void MetroPowerOnIndustryCargo(Industry *i);
void MetroPowerOnCargoDelivered(const Station *st, CargoType cargo, uint amount);
bool IsMetroPowerStationIndustry(const Industry *i);
std::vector<std::string> MetroPowerGetIndustryLines(const Industry *i);

/* Trains and trams. */
uint MetroPowerGetTrainPowerPercent(const Vehicle *front);
uint MetroPowerGetTraction(const Vehicle *front);
bool MetroPowerRailTypeNeedsGrid(RailType railtype);
bool MetroPowerIsTrackFed(TileIndex tile, Owner owner, bool tram);
Owner MetroPowerGetTramTrackOwner(TileIndex tile);
bool MetroPowerHasWorkingVentNear(const TileArea &area, uint radius, Owner owner);

/* Drawing. */
void MetroPowerDrawTile(const TileInfo *ti);
uint MetroPowerGetSubstationImage(uint32_t object);

/* Network window. */
struct MetroPowerNetworkInfo {
	bool valid = false;
	CompanyID owner = CompanyID::Invalid();
	uint32_t capacity_kw = 0;       ///< Power the plants can give now.
	uint32_t nominal_kw = 0;        ///< Power of the plants at full output.
	uint32_t vent_demand_kw = 0;    ///< Demand of the vent shafts.
	uint32_t track_demand_kw = 0;   ///< Demand of the electric trains.
	uint32_t supplied_kw = 0;       ///< Demand that is fed.
	uint32_t peak_kw = 0;           ///< Demand if every train pulls at once.
	uint track_percent = 100;       ///< Share of their demand that the tracks get.
	uint batteries = 0;
	uint battery_percent = 0;       ///< Charge of all batteries together.
	uint32_t battery_kw = 0;        ///< Power that comes from the batteries now.
	uint line_tiles = 0;
	uint substations = 0;
	uint substations_off = 0;       ///< Substations cut off by the blackout or without any plant.
	uint vents = 0;
	uint vents_off = 0;             ///< Vent shafts without power and without a diesel.
	uint vents_diesel = 0;          ///< Vent shafts on the emergency diesel.
	uint trains = 0;                ///< Electric trains of the network.
	uint trains_unpowered = 0;      ///< Electric trains without power.
	bool tracks_first = false;
	std::vector<std::string> plants; ///< One line per plant.
};
MetroPowerNetworkInfo MetroPowerGetNetworkInfo(TileIndex tile);

/** Kind of an item of the grid on the map modes. */
enum class MetroPowerMapKind : uint8_t {
	Line,
	Plant,
	Substation,
	Vent,
};

/** A line tile or building of the grid for the map modes. */
struct MetroPowerMapItem {
	TileIndex tile;
	Owner owner;
	MetroPowerMapKind kind;
	uint8_t state;         ///< Substation: 1 powered, 2 cut off. Vent shaft: 0 not working, 1 from the grid, 2 on the diesel.
	uint16_t load_percent; ///< Demand of its network in percent of the power the plants give now (999 = no power at all).
};

std::vector<MetroPowerMapItem> MetroPowerGetMapItems();
uint MetroPowerSubstationRadius();
uint MetroPowerVentRadius();
std::vector<std::string> MetroPowerGetBuildingLines(TileIndex tile);
void ShowMetroPowerNetworkWindow(TileIndex tile);
void ShowMetroPowerToolbar();

bool ConMetroPower(std::span<std::string_view> argv);

#endif /* METRO_POWER_H */
