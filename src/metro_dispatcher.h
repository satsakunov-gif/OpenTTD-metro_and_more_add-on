/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file metro_dispatcher.h Metro mod: dispatcher, manual control of one vehicle (stage 9). */

#ifndef METRO_DISPATCHER_H
#define METRO_DISPATCHER_H

#include "direction_type.h"
#include "station_type.h"
#include "tile_type.h"
#include "track_type.h"
#include "vehicle_type.h"

#include <span>
#include <string_view>

struct Train;
struct RoadVehicle;
struct Ship;
struct Aircraft;

/** Direction keys of the free mode, as bits. */
enum MetroDispatchKey : uint8_t {
	MDK_W = 1, ///< Up on the screen.
	MDK_A = 2, ///< Left.
	MDK_S = 4, ///< Down.
	MDK_D = 8, ///< Right.
	MDK_ALL = 15,
};

/** What to do at a station in the free mode. */
enum class MetroDispatchService : uint8_t {
	None,
	Load,
	Unload,
};

/** What the dispatcher command does. */
enum class MetroDispatchAction : uint8_t {
	Start,    ///< Take the vehicle under control.
	Stop,     ///< Give it back.
	Mode,     ///< 0 = autopilot (the orders), 1 = free.
	Keys,     ///< Free mode: held direction keys, #MetroDispatchKey bits.
	Service,  ///< Free mode: #MetroDispatchService here or at the next station.
	PassRed,  ///< Train: pass the red signal ahead, for a fine.
};

void MetroDispatchReset();
bool MetroDispatchIsControlled(const Vehicle *v);
bool MetroDispatchIsFree(const Vehicle *v);
int MetroDispatchAdjustSpeed(const Vehicle *front, int max_speed);
void MetroDispatchProcessOrders(Vehicle *v);
bool MetroDispatchTakeReverse(const Vehicle *v);
bool MetroDispatchStaysInDepot(const Vehicle *v);
bool MetroDispatchStopsAtStation(const Vehicle *v, StationID station);
StationID MetroDispatchTakeStation(const Vehicle *v);
void MetroDispatchBeginLoading(Vehicle *v);
TrackBits MetroDispatchFilterTrainTracks(const Train *t, DiagDirection enterdir, TrackBits tracks);
bool MetroDispatchReservePath(const Train *t, TileIndex tile, Trackdir td);
void MetroDispatchRechoosePath(Train *t);
Trackdir MetroDispatchChooseRoadTrackdir(const RoadVehicle *v, DiagDirection enterdir, TrackdirBits trackdirs);
void MetroDispatchTurnRoadVehicle(RoadVehicle *v);
Track MetroDispatchChooseShipTrack(const Ship *v, TrackBits tracks);
bool MetroDispatchHoldsShip(const Ship *v);
bool MetroDispatchTakesOff(const Aircraft *v);
bool MetroDispatchFliesFree(const Aircraft *v);
Direction MetroDispatchFlightDirection(const Aircraft *v);
void MetroDispatchHoldKey(uint letter, bool down);
bool MetroDispatchHandleKey(uint16_t keycode);
void MetroDispatchStart(VehicleID vehicle);
bool ConMetroDispatch(std::span<std::string_view> argv);

#endif /* METRO_DISPATCHER_H */
