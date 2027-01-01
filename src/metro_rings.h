/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file metro_rings.h Metro mod: rings, named groups of towns and vehicles of all types. */

#ifndef METRO_RINGS_H
#define METRO_RINGS_H

#include "company_type.h"
#include "town_type.h"
#include "vehicle_type.h"

#include <span>
#include <string>
#include <string_view>
#include <vector>

struct Town;
struct Vehicle;

/** A ring of a company (saved in the MTRG chunk, its members in MTRM). */
struct MetroRing {
	uint16_t id = 0;
	uint8_t company = 0;
	std::string name;
	std::vector<uint16_t> towns;    ///< In the order they were added.
	std::vector<uint32_t> vehicles; ///< Primary vehicles of any type.
	std::vector<uint32_t> called;   ///< Vehicles called to a depot that have not arrived yet.
};

/** What #CmdMetroRingEdit does with a ring. */
enum class MetroRingAction : uint8_t {
	Create,        ///< New ring with the name in the text.
	Delete,
	Rename,
	AddTown,       ///< Value: town.
	RemoveTown,
	AddVehicle,    ///< Value: vehicle; the towns of its orders are added too.
	RemoveVehicle,
	Collect,       ///< Add all vehicles that run only between towns of the ring.
	ToDepot,       ///< Send all vehicles to a depot and stop them there.
	Resume,        ///< Cancel the way to the depot and start the vehicles that stand in one.
	End,
};

extern std::vector<MetroRing> _metro_rings;

static constexpr uint METRO_RING_NAME_CHARS = 32; ///< Longest name of a ring, with the terminator.

void MetroRingsReset();
void MetroRingsOnTownDeleted(TownID town);
void MetroRingsOnVehicleDeleted(VehicleID vehicle);
void MetroRingsOnVehicleReplaced(VehicleID from, VehicleID to);
const MetroRing *MetroRingGet(uint16_t id);
std::vector<uint16_t> MetroVehicleTowns(const Vehicle *v);
void ShowMetroRingsWindow();
bool ConMetroRings(std::span<std::string_view> argv);

#endif /* METRO_RINGS_H */
