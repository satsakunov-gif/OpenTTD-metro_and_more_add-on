/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/**
 * @file metro_dispatcher.cpp Metro mod: dispatcher, manual control of a vehicle in real time (decisions of the user).
 *
 * The "Dispatcher" button of a vehicle window takes the vehicle under control; the main view follows it. Two modes:
 * "Autopilot", the vehicle follows its orders as usual, and "Free", the orders are ignored and the vehicle is driven with
 * W / A / S / D, which are directions on the screen (two keys together give the diagonals). While a key is held the vehicle
 * accelerates to its maximum speed, released it brakes to a halt; at a junction it takes the way nearest to the held
 * direction; the opposite direction stops it and turns it back. L and U load and unload at the station the vehicle stands
 * at, or at the next one it comes to. Aircraft take off with any direction key, fly freely and land with L or U at the
 * nearest airport. A train can run the red signal ahead (R) for a fine of 10 rail pieces. Esc ends it. The control is not
 * saved. Numbers: table/metro_dispatcher_tables.h.
 */

#include "stdafx.h"
#include "metro_dispatcher.h"
#include "metro_power.h"
#include "metro_dispatcher_cmd.h"
#include "aircraft.h"
#include "airport.h"
#include "depot_map.h"
#include "metro_overlay.h"
#include "infrastructure_func.h"
#include "pbs.h"
#include "vehicle_func.h"
#include "water_map.h"
#include "station_map.h"
#include "misc_cmd.h"
#include "thread.h"
#include "openttd.h"
#include "command_func.h"
#include "company_func.h"
#include "console_func.h"
#include "console_type.h"
#include "core/string_consumer.hpp"
#include "economy_func.h"
#include "gfx_func.h"
#include "order_base.h"
#include "order_cmd.h"
#include "rail_map.h"
#include "road_map.h"
#include "roadveh.h"
#include "ship.h"
#include "station_base.h"
#include "strings_func.h"
#include "train.h"
#include "train_cmd.h"
#include "vehicle_base.h"
#include "network/network.h"
#include "vehicle_cmd.h"
#include "viewport_func.h"
#include "window_func.h"
#include "window_gui.h"
#include "pathfinder/follow_track.hpp"
#include "table/strings.h"
#include "table/metro_dispatcher_tables.h"

#include "safeguards.h"

/** What an aircraft does in the free mode. */
enum class MetroDispatchAir : uint8_t {
	None,    ///< It flies where the keys say, or stands.
	Takeoff, ///< On its way from the terminal or the hangar into the air.
	Landing, ///< On its way to the terminal of #MetroDispatchState::landing.
};

/** The vehicle under control (one at a time, not saved). */
struct MetroDispatchState {
	VehicleID vehicle = VehicleID::Invalid();
	bool free = false;                            ///< Free mode; otherwise the autopilot follows the orders.
	uint8_t keys = 0;                             ///< Held direction keys, #MetroDispatchKey bits.
	bool drive = false;                           ///< A direction is held: go.
	Direction heading = Direction::Invalid;       ///< The last held direction.
	bool reverse = false;                         ///< The held direction is behind: stop and turn back.
	bool rechoose = false;                        ///< The direction has changed: a reserved path has to follow it.
	MetroDispatchService service = MetroDispatchService::None; ///< What to do at the station here or at the next one.
	MetroDispatchAir air = MetroDispatchAir::None;
	StationID landing = StationID::Invalid();     ///< Airport to land at.
	uint fines = 0;                               ///< Red signals run.
	Money fined = 0;
};

static MetroDispatchState _dispatch;
static uint8_t _held_keys = 0;                    ///< Direction keys that are down on the keyboard, #MetroDispatchKey bits.

void MetroDispatchReset()
{
	_dispatch = {};
	CloseWindowById(WindowClass::MetroDispatcher, 0);
}

bool MetroDispatchIsControlled(const Vehicle *v)
{
	return _dispatch.vehicle != VehicleID::Invalid() && v != nullptr && v->index == _dispatch.vehicle;
}

/** Whether the vehicle is driven by hand, its orders are ignored. */
bool MetroDispatchIsFree(const Vehicle *v)
{
	return _dispatch.free && MetroDispatchIsControlled(v);
}

/** Speed limit of a vehicle driven by hand, in its own speed units. */
int MetroDispatchAdjustSpeed(const Vehicle *front, int max_speed)
{
	if (!MetroDispatchIsFree(front)) return max_speed;
	if (front->type == VehicleType::Aircraft) {
		if (Aircraft::From(front)->state != FLYING || _dispatch.air != MetroDispatchAir::None || _dispatch.drive) return max_speed; // At the airport the game moves it.
		return Aircraft::From(front)->subtype == AIR_HELICOPTER ? 0 : front->vcache.cached_max_speed / 2; // An airplane can't stop in the air.
	}
	if (!_dispatch.drive) return 0;
	return _dispatch.reverse && front->type != VehicleType::Road ? 0 : max_speed; // Road vehicles turn round on the move.
}

/** Angle between two directions in eighths of a circle (0..4). */
static uint DirAngle(Direction a, Direction b)
{
	uint d = (to_underlying(a) - to_underlying(b) + 8) % 8;
	return std::min(d, 8 - d);
}

/** Direction on the screen of the held keys, or invalid. */
static Direction HeadingOfKeys(uint8_t keys)
{
	int x = ((keys & MDK_D) != 0 ? 1 : 0) - ((keys & MDK_A) != 0 ? 1 : 0);
	int y = ((keys & MDK_S) != 0 ? 1 : 0) - ((keys & MDK_W) != 0 ? 1 : 0);
	static constexpr Direction headings[3][3] = {
		{Direction::NW, Direction::N, Direction::NE},
		{Direction::W, Direction::Invalid, Direction::E},
		{Direction::SW, Direction::S, Direction::SE},
	};
	return headings[y + 1][x + 1];
}

/** Direction of motion of a vehicle. */
static Direction MotionOf(const Vehicle *v)
{
	return v->type == VehicleType::Train ? Train::From(v)->GetMovingFront()->GetMovingDirection() : v->direction;
}

/** The trackdir whose exit is nearest to the held direction; straight on if two are equally near. */
static Trackdir NearestTrackdir(DiagDirection enterdir, TrackdirBits trackdirs)
{
	Trackdir best = INVALID_TRACKDIR;
	uint best_score = UINT_MAX;
	for (Trackdir td : SetTrackdirBitIterator(trackdirs)) {
		DiagDirection exitdir = TrackdirToExitdir(td);
		uint score = (_dispatch.heading == Direction::Invalid ? 0 : DirAngle(DiagDirToDir(exitdir), _dispatch.heading) * 2) + (exitdir == enterdir ? 0 : 1);
		if (score < best_score) {
			best_score = score;
			best = td;
		}
	}
	return best;
}

TrackBits MetroDispatchFilterTrainTracks(const Train *t, DiagDirection enterdir, TrackBits tracks)
{
	if (!MetroDispatchIsFree(t) || KillFirstBit(tracks) == TRACK_BIT_NONE) return tracks;
	return TrackToTrackBits(TrackdirToTrack(NearestTrackdir(enterdir, TrackBitsToTrackdirBits(tracks) & DiagdirReachesTrackdirs(enterdir))));
}

Trackdir MetroDispatchChooseRoadTrackdir(const RoadVehicle *v, DiagDirection enterdir, TrackdirBits trackdirs)
{
	if (!MetroDispatchIsFree(v->First())) return INVALID_TRACKDIR;
	return NearestTrackdir(enterdir, trackdirs);
}

Track MetroDispatchChooseShipTrack(const Ship *v, TrackBits tracks)
{
	if (!MetroDispatchIsFree(v)) return INVALID_TRACK;
	Direction course = _dispatch.heading == Direction::Invalid ? v->direction : _dispatch.heading;
	Track best = INVALID_TRACK;
	uint best_angle = UINT_MAX;
	for (Track track : SetTrackBitIterator(tracks)) {
		/* The way along the track that goes on rather than back. */
		Trackdir td = TrackToTrackdir(track);
		if (DirAngle(TrackdirToDirection(ReverseTrackdir(td)), v->direction) < DirAngle(TrackdirToDirection(td), v->direction)) td = ReverseTrackdir(td);
		uint angle = DirAngle(TrackdirToDirection(td), course);
		if (angle < best_angle) {
			best_angle = angle;
			best = track;
		}
	}
	return best;
}

/** Whether a ship with no water ahead has to stay where it is; otherwise it turns back. */
bool MetroDispatchHoldsShip(const Ship *v)
{
	return MetroDispatchIsFree(v) && !(_dispatch.drive && _dispatch.heading != Direction::Invalid && DirAngle(v->direction, _dispatch.heading) >= 2);
}

/** Whether the vehicle waits inside the depot for a direction key. */
bool MetroDispatchStaysInDepot(const Vehicle *v)
{
	return MetroDispatchIsFree(v) && !_dispatch.drive;
}

/** Direction an aircraft in the free flight turns to. */
Direction MetroDispatchFlightDirection(const Aircraft *v)
{
	return _dispatch.drive ? _dispatch.heading : v->direction;
}

/* ---------------------------------------------------------------------------------------------- */
/* Path of a train                                                                                */
/* ---------------------------------------------------------------------------------------------- */

using ReservedPath = std::vector<std::pair<TileIndex, Trackdir>>;

/** Reserve all of a path or nothing. */
static bool ReservePath(const Train *t, const ReservedPath &path)
{
	for (size_t i = 0; i < path.size(); i++) {
		if (TryReserveRailTrackdir(t, path[i].first, path[i].second)) continue;
		while (i-- > 0) UnreserveRailTrackdir(path[i].first, path[i].second);
		return false;
	}
	return true;
}

/** Add the tile the follower has reached, with all tiles of a platform. */
static void AddFollowed(ReservedPath &path, const CFollowTrackRail &ft, Trackdir td)
{
	if (ft.is_station) {
		for (int i = ft.tiles_skipped; i > 0; i--) path.emplace_back(ft.new_tile - TileOffsByDiagDir(ft.exitdir) * i, td);
	}
	path.emplace_back(ft.new_tile, td);
}

/**
 * Reserve the path of a train driven by hand: along the track, at every junction the way nearest to the held direction,
 * up to the first safe waiting position.
 * @return Whether the path is free and reserved now.
 */
bool MetroDispatchReservePath(const Train *t, TileIndex tile, Trackdir td)
{
	const bool forbid_90deg = _settings_game.pf.forbid_90_deg;
	CFollowTrackRail ft(t);
	ReservedPath path;
	while (ft.Follow(tile, td)) {
		TrackdirBits bits = ft.new_td_bits;
		if (ft.tiles_skipped == 0 && Rail90DegTurnDisallowedTilesFromTrackdir(ft.old_tile, ft.new_tile, ft.old_td, forbid_90deg)) bits &= ~TrackdirCrossesTrackdirs(ft.old_td);
		if (bits == TRACKDIR_BIT_NONE) break;
		Trackdir next = NearestTrackdir(ft.exitdir, bits);
		if (HasOnewaySignalBlockingTrackdir(ft.new_tile, next)) break;
		if (std::ranges::find(path, std::pair(ft.new_tile, next)) != path.end()) return false; // A loop without a place to wait.
		if (HasReservedTracks(ft.new_tile, TrackToTrackBits(TrackdirToTrack(next)))) return false;
		AddFollowed(path, ft, next);
		tile = ft.new_tile;
		td = next;
		if (IsSafeWaitingPosition(t, tile, td, true, forbid_90deg)) {
			if (!IsWaitingPositionFree(t, tile, td, forbid_90deg)) return false;
			break;
		}
	}
	return ReservePath(t, path);
}

/** The held direction has changed: lead the path reserved ahead of the train there, if that way is free. */
void MetroDispatchRechoosePath(Train *t)
{
	if (!_dispatch.rechoose || !MetroDispatchIsFree(t)) return;
	_dispatch.rechoose = false;
	const Train *front = t->GetMovingFront();
	if (_dispatch.reverse || t->flags.Test(VehicleRailFlag::Stuck) || (front->track & TRACK_BIT_WORMHOLE) || front->track == TRACK_BIT_DEPOT || IsTileType(front->tile, TileType::TunnelBridge)) return;

	ReservedPath old;
	const Trackdir front_td = front->GetVehicleTrackdir();
	Trackdir td = front_td;
	CFollowTrackRail ft(t, t->GetIndirectCompatibleRailTypes());
	for (TileIndex tile = front->tile; ft.Follow(tile, td); tile = ft.new_tile) {
		TrackdirBits bits = ft.new_td_bits & TrackBitsToTrackdirBits(GetReservedTrackbits(ft.new_tile));
		if (bits == TRACKDIR_BIT_NONE) break;
		td = FindFirstTrackdir(bits);
		if (std::ranges::find(old, std::pair(ft.new_tile, td)) != old.end()) break;
		AddFollowed(old, ft, td);
	}
	if (old.empty()) return;

	FreeTrainTrackReservation(t);
	if (IsRailStationTile(front->tile)) SetRailStationPlatformReservation(front->tile, TrackdirToExitdir(front_td), true);
	/* The platform the train stands at stays reserved: the path starts behind it. */
	PBSTileInfo origin = FollowTrainReservation(t);
	if (!MetroDispatchReservePath(t, origin.tile, origin.trackdir)) {
		for (const auto &[tile, trackdir] : old) TryReserveRailTrackdir(t, tile, trackdir);
	}
	TryReserveRailTrack(front->tile, TrackdirToTrack(front_td));
	if (_settings_game.vehicle.train_braking_model == TBM_REALISTIC) FillTrainReservationLookAhead(t);
}

/** Whether the train has to be turned back now: it has stopped and the held direction is behind it. */
bool MetroDispatchTakeReverse(const Vehicle *v)
{
	if (!_dispatch.reverse || !_dispatch.drive || !MetroDispatchIsFree(v) || v->cur_speed != 0) return false;
	_dispatch.reverse = false;
	return true;
}

/** A road vehicle turns round at the edge of a tile, while the held direction is behind it. */
void MetroDispatchTurnRoadVehicle(RoadVehicle *v)
{
	if (!_dispatch.reverse || !MetroDispatchIsFree(v)) return;
	if (DirAngle(v->direction, _dispatch.heading) < 3) {
		_dispatch.reverse = false;
		v->reverse_ctr = 0;
	} else if (v->reverse_ctr == 0 && v->overtaking == 0 && v->state != RVSB_WORMHOLE && !(MayHaveRoad(v->tile) && GetRoadCachedOneWayState(v->tile) != RCOWS_NORMAL)) {
		v->reverse_ctr = 180;
	}
}

/* ---------------------------------------------------------------------------------------------- */
/* Stations                                                                                       */
/* ---------------------------------------------------------------------------------------------- */

static bool IsAtTerminal(const Aircraft *a)
{
	return ((a->state >= TERM1 && a->state <= HELIPAD2) || (a->state >= TERM7 && a->state <= HELIPAD3)) && a->pos == a->previous_pos;
}

/** The station a vehicle can load and unload at from where it is now, or invalid. */
static StationID StationHere(const Vehicle *v)
{
	switch (v->type) {
		case VehicleType::Train: {
			const Train *front = Train::From(v)->GetMovingFront();
			if ((front->track & TRACK_BIT_WORMHOLE) || !IsRailStationTile(front->tile) || !IsInfraTileUsageAllowed(v->type, v->owner, front->tile)) return StationID::Invalid();
			return GetStationIndex(front->tile);
		}
		case VehicleType::Road: {
			const RoadVehicle *rv = RoadVehicle::From(v);
			if (rv->state == RVSB_WORMHOLE || !IsStationRoadStopTile(v->tile) || !IsInfraTileUsageAllowed(v->type, v->owner, v->tile)) return StationID::Invalid();
			if (GetRoadStopType(v->tile) != (rv->IsBus() ? RoadStopType::Bus : RoadStopType::Truck)) return StationID::Invalid();
			return GetStationIndex(v->tile);
		}
		case VehicleType::Ship:
			if (Ship::From(v)->state == TRACK_BIT_WORMHOLE || !IsValidTile(v->tile) || !IsDockingTile(v->tile)) return StationID::Invalid();
			for (const Station *st : Station::Iterate()) {
				if (st->facilities.Test(StationFacility::Dock) && st->docking_station.Contains(v->tile) && IsShipDestinationTile(v->tile, st->index) &&
						(st->owner == OWNER_NONE || IsInfraUsageAllowed(v->type, v->owner, st->owner))) return st->index;
			}
			return StationID::Invalid();
		case VehicleType::Aircraft: {
			const Aircraft *a = Aircraft::From(v);
			return IsAtTerminal(a) && Station::IsValidID(a->targetairport) ? a->targetairport : StationID::Invalid();
		}
		default:
			return StationID::Invalid();
	}
}

/** Whether a vehicle driven by hand stops at the station it is passing. */
bool MetroDispatchStopsAtStation(const Vehicle *v, StationID station)
{
	return _dispatch.service != MetroDispatchService::None && Station::IsValidID(station) && StationHere(v) == station;
}

/** The station the vehicle has to begin loading at now, or invalid: load or unload is asked for and it stands there. */
StationID MetroDispatchTakeStation(const Vehicle *v)
{
	if (_dispatch.service == MetroDispatchService::None || !MetroDispatchIsFree(v) || v->current_order.IsAnyLoadingType()) return StationID::Invalid();
	if (v->cur_speed != 0 && v->type != VehicleType::Ship) return StationID::Invalid(); // Ships stop at a dock at once, as with orders.
	return StationHere(v);
}

/** The vehicle begins to load at #Vehicle::last_station_visited: what it does there. */
void MetroDispatchBeginLoading(Vehicle *v)
{
	v->current_order.MakeGoToStation(v->last_station_visited);
	if (_dispatch.service == MetroDispatchService::Load) v->current_order.SetUnloadType(OrderUnloadType::NoUnload);
	if (_dispatch.service == MetroDispatchService::Unload) {
		v->current_order.SetUnloadType(OrderUnloadType::Unload);
		v->current_order.SetLoadType(OrderLoadType::NoLoad);
	}
	v->current_order.MakeLoading(true);
	v->current_order.SetNonStopType(ONSF_STOP_EVERYWHERE); // Not in the timetable.
	_dispatch.service = MetroDispatchService::None;
	_dispatch.air = MetroDispatchAir::None;
}

/** The orders of a vehicle driven by hand: none, except those that lead an aircraft into the air and to an airport. */
void MetroDispatchProcessOrders(Vehicle *v)
{
	if (v->current_order.IsAnyLoadingType()) return;
	if (v->current_order.IsType(OT_LEAVESTATION)) {
		if (v->type != VehicleType::Road) return; // The others handle it themselves, at once.
		v->PlayLeaveStationSound();
	}
	StationID airport = StationID::Invalid();
	if (v->type == VehicleType::Aircraft) {
		if (_dispatch.air == MetroDispatchAir::Takeoff) airport = Aircraft::From(v)->targetairport;
		if (_dispatch.air == MetroDispatchAir::Landing) airport = _dispatch.landing;
		if (!Station::IsValidID(airport)) _dispatch.air = MetroDispatchAir::None;
	}
	if (_dispatch.air != MetroDispatchAir::None) {
		if (!v->current_order.IsType(OT_GOTO_STATION) || v->current_order.GetDestination() != airport) v->current_order.MakeGoToStation(airport);
		return;
	}
	if (v->current_order.IsType(OT_NOTHING)) return;
	v->current_order.Free();
	if (v->type != VehicleType::Aircraft) v->SetDestTile(INVALID_TILE);
}

/** Whether the aircraft leaves the airport (rather than goes from the hangar to a terminal). */
bool MetroDispatchTakesOff(const Aircraft *v)
{
	return _dispatch.air == MetroDispatchAir::Takeoff && MetroDispatchIsFree(v);
}

/** Whether an aircraft in the air goes where the keys say; otherwise the game leads it to the airport. */
bool MetroDispatchFliesFree(const Aircraft *v)
{
	if (!MetroDispatchIsFree(v) || v->state != FLYING) return false;
	if (_dispatch.air == MetroDispatchAir::Takeoff) _dispatch.air = MetroDispatchAir::None;
	return _dispatch.air != MetroDispatchAir::Landing;
}

/** Nearest airport the aircraft can use. */
static StationID NearestAirport(const Aircraft *v)
{
	StationID best = StationID::Invalid();
	uint best_dist = UINT_MAX;
	for (const Station *st : Station::Iterate()) {
		if (!st->facilities.Test(StationFacility::Airport) || st->airport.IsEmpty() || st->airport.blocks.Test(AirportBlock::AirportClosed)) continue;
		if (!IsInfraUsageAllowed(VehicleType::Aircraft, v->owner, st->owner) || !CanVehicleUseStation(v, st)) continue;
		uint dist = DistanceManhattan(TileVirtXY(std::max(v->x_pos, 0), std::max(v->y_pos, 0)), st->airport.tile);
		if (dist < best_dist) {
			best_dist = dist;
			best = st->index;
		}
	}
	return best;
}

/** Next signal ahead of a train: -1 none within the lookahead, 0 red, 1 green, 2 a one-way signal of the other direction, 3 none and the track ends; @p tile is set to its tile. */
static int SignalAhead(const Train *t, TileIndex *signal_tile = nullptr)
{
	const Train *front = t->GetMovingFront();
	TileIndex tile = front->tile;
	Trackdir td = front->GetVehicleTrackdir();
	if (td == INVALID_TRACKDIR || (!IsTileType(tile, TileType::Railway) && !IsTileType(tile, TileType::Station))) return -1;
	CFollowTrackRail ft(t);
	for (uint i = 0; i < METRO_DISPATCH_SIGNAL_LOOKAHEAD; i++) {
		if (!ft.Follow(tile, td)) return 3;
		tile = ft.new_tile;
		TrackdirBits bits = ft.new_td_bits;
		TrackdirBits reserved = bits & TrackBitsToTrackdirBits(GetReservedTrackbits(tile));
		if (ft.tiles_skipped == 0 && Rail90DegTurnDisallowedTilesFromTrackdir(ft.old_tile, ft.new_tile, ft.old_td, _settings_game.pf.forbid_90_deg)) bits &= ~TrackdirCrossesTrackdirs(ft.old_td);
		if (bits == TRACKDIR_BIT_NONE) return 3;
		td = reserved != TRACKDIR_BIT_NONE ? FindFirstTrackdir(reserved) : (MetroDispatchIsFree(t) ? NearestTrackdir(ft.exitdir, bits) : FindFirstTrackdir(bits));
		if (IsTileType(tile, TileType::Railway) && HasSignals(tile) && HasSignalOnTrackdir(tile, td)) {
			if (signal_tile != nullptr) *signal_tile = tile;
			return GetSignalStateByTrackdir(tile, td) == SignalState::Green ? 1 : 0;
		}
		if (HasOnewaySignalBlockingTrackdir(tile, td)) {
			if (signal_tile != nullptr) *signal_tile = tile;
			return 2;
		}
	}
	return -1;
}

/** Whether the path a standing train needs is reserved by another one: nothing is reserved right ahead of it, but further on it is. */
static bool IsWayTaken(const Train *t)
{
	const Train *front = t->GetMovingFront();
	TileIndex tile = front->tile;
	Trackdir td = front->GetVehicleTrackdir();
	if (td == INVALID_TRACKDIR || (!IsTileType(tile, TileType::Railway) && !IsTileType(tile, TileType::Station))) return false;
	CFollowTrackRail ft(t);
	for (uint i = 0; i < METRO_DISPATCH_SIGNAL_LOOKAHEAD; i++) {
		if (!ft.Follow(tile, td)) return false;
		tile = ft.new_tile;
		if ((ft.new_td_bits & TrackBitsToTrackdirBits(GetReservedTrackbits(tile))) != TRACKDIR_BIT_NONE) return i > 0;
		td = NearestTrackdir(ft.exitdir, ft.new_td_bits);
	}
	return false;
}

static Money RedSignalFine()
{
	return _price[Price::BuildRail] * METRO_DISPATCH_RED_FINE_PIECES;
}

/** Start a vehicle that was stopped by hand. */
static void StartIfStopped(Vehicle *v)
{
	if (v->vehstatus.Test(VehState::Stopped)) Command<Commands::StartStopVehicle>::Do(DoCommandFlag::Execute, v->index, false);
}

/** The held direction keys have changed. */
static void ApplyKeys(Vehicle *v, uint8_t keys)
{
	_dispatch.keys = keys;
	Direction heading = HeadingOfKeys(keys);
	if (heading == Direction::Invalid) {
		if (v->type == VehicleType::Road && _dispatch.reverse) RoadVehicle::From(v)->reverse_ctr = 0;
		_dispatch.drive = false;
		_dispatch.reverse = false;
		return;
	}
	if (_dispatch.drive && _dispatch.heading == heading) return;
	_dispatch.drive = true;
	_dispatch.heading = heading;
	_dispatch.rechoose = true;
	StartIfStopped(v);
	if (v->current_order.IsAnyLoadingType()) v->LeaveStation();
	if (v->type == VehicleType::Aircraft) {
		if (_dispatch.air == MetroDispatchAir::Landing && Aircraft::From(v)->state == FLYING) {
			_dispatch.air = MetroDispatchAir::None; // The landing is broken off.
			_dispatch.service = MetroDispatchService::None;
		}
		if (_dispatch.air == MetroDispatchAir::None && Aircraft::From(v)->state != FLYING) _dispatch.air = MetroDispatchAir::Takeoff;
		return;
	}
	/* Only a new direction can turn the vehicle back, not a bend of the track. */
	_dispatch.reverse = !v->IsChainInDepot() && DirAngle(MotionOf(v), heading) >= 3;
}

/**
 * Manual control of a vehicle.
 * @param flags Command flags.
 * @param vehicle The vehicle (its first part).
 * @param action #MetroDispatchAction.
 * @param value Mode, keys or service of the action.
 */
CommandCost CmdMetroDispatchControl(DoCommandFlags flags, VehicleID vehicle, uint8_t action, int32_t value)
{
	if (_networking) return CommandCost(STR_METRO_DISPATCH_ERR_NETWORK); // One vehicle for the whole game and not saved: the computers would differ.
	Vehicle *v = Vehicle::GetIfValid(vehicle);
	if (v == nullptr || !v->IsPrimaryVehicle()) return CMD_ERROR;
	CommandCost ret = CheckOwnership(v->owner);
	if (ret.Failed()) return ret;
	auto a = static_cast<MetroDispatchAction>(action);
	if (a != MetroDispatchAction::Start && a != MetroDispatchAction::Stop && _dispatch.vehicle != vehicle) return CMD_ERROR;
	MetroUndergroundScope metro_scope(MetroIsUndergroundTrain(v));

	switch (a) {
		case MetroDispatchAction::Start:
			if (flags.Test(DoCommandFlag::Execute)) {
				_dispatch = {};
				_dispatch.vehicle = vehicle;
			}
			return CommandCost();
		case MetroDispatchAction::Stop:
			if (flags.Test(DoCommandFlag::Execute) && _dispatch.vehicle == vehicle) _dispatch = {};
			return CommandCost();
		case MetroDispatchAction::Mode:
			if (flags.Test(DoCommandFlag::Execute)) {
				MetroDispatchState state;
				state.vehicle = vehicle;
				state.free = value != 0;
				state.fines = _dispatch.fines;
				state.fined = _dispatch.fined;
				_dispatch = state;
			}
			return CommandCost();
		case MetroDispatchAction::Keys:
			if (!_dispatch.free || value < 0 || value > MDK_ALL) return CMD_ERROR;
			if (flags.Test(DoCommandFlag::Execute)) ApplyKeys(v, static_cast<uint8_t>(value));
			return CommandCost();
		case MetroDispatchAction::Service: {
			if (!_dispatch.free || value < 0 || value > to_underlying(MetroDispatchService::Unload)) return CMD_ERROR;
			auto service = static_cast<MetroDispatchService>(value);
			StationID landing = StationID::Invalid();
			if (v->type == VehicleType::Aircraft && service != MetroDispatchService::None && StationHere(v) == StationID::Invalid()) {
				const Aircraft *aircraft = Aircraft::From(v);
				landing = aircraft->state == FLYING ? NearestAirport(aircraft) : aircraft->targetairport;
				if (!Station::IsValidID(landing)) return CommandCost(STR_METRO_DISPATCH_ERR_NO_AIRPORT);
			}
			if (flags.Test(DoCommandFlag::Execute)) {
				if (service != MetroDispatchService::None && v->current_order.IsAnyLoadingType()) v->LeaveStation(); // The other thing now.
				_dispatch.service = service;
				_dispatch.landing = landing;
				if (v->type == VehicleType::Aircraft) _dispatch.air = landing == StationID::Invalid() ? MetroDispatchAir::None : MetroDispatchAir::Landing;
				if (service != MetroDispatchService::None) StartIfStopped(v);
			}
			return CommandCost();
		}
		case MetroDispatchAction::PassRed: {
			if (v->type != VehicleType::Train) return CMD_ERROR;
			int signal = SignalAhead(Train::From(v));
			bool red = signal == 0 || signal == 2;
			CommandCost cost(ExpensesType::Other);
			if (red) cost.AddCost(RedSignalFine());
			if (flags.Test(DoCommandFlag::Execute)) {
				Command<Commands::ForceTrainProceed>::Do(flags, vehicle);
				if (red) {
					_dispatch.fines++;
					_dispatch.fined += RedSignalFine();
				}
			}
			return cost;
		}
		default:
			return CMD_ERROR;
	}
}

/* ---------------------------------------------------------------------------------------------- */
/* Panel                                                                                          */
/* ---------------------------------------------------------------------------------------------- */

enum MetroDispatcherWidgets : WidgetID {
	WID_MDP_CAPTION,
	WID_MDP_AUTOPILOT, ///< Mode: follow the orders.
	WID_MDP_FREE,      ///< Mode: drive by hand.
	WID_MDP_INFO,      ///< Speed, what the vehicle does, station, signal.
	WID_MDP_W,         ///< Direction keys, also for the mouse.
	WID_MDP_A,
	WID_MDP_S,
	WID_MDP_D,
	WID_MDP_LOAD,
	WID_MDP_UNLOAD,
	WID_MDP_RED,       ///< Train: pass the red signal.
	WID_MDP_EXIT,
};

static constexpr std::initializer_list<NWidgetPart> _nested_metro_dispatcher_widgets = {
	NWidget(NWID_HORIZONTAL),
		NWidget(WWT_CLOSEBOX, Colours::Grey),
		NWidget(WWT_CAPTION, Colours::Grey, WID_MDP_CAPTION), SetStringTip(STR_METRO_DISPATCH_CAPTION, STR_TOOLTIP_WINDOW_TITLE_DRAG_THIS),
		NWidget(WWT_STICKYBOX, Colours::Grey),
	EndContainer(),
	NWidget(NWID_HORIZONTAL, NWidContainerFlag::EqualSize),
		NWidget(WWT_TEXTBTN, Colours::Grey, WID_MDP_AUTOPILOT), SetFill(1, 0), SetStringTip(STR_METRO_DISPATCH_AUTOPILOT, STR_METRO_DISPATCH_AUTOPILOT_TOOLTIP),
		NWidget(WWT_TEXTBTN, Colours::Grey, WID_MDP_FREE), SetFill(1, 0), SetStringTip(STR_METRO_DISPATCH_FREE, STR_METRO_DISPATCH_FREE_TOOLTIP),
	EndContainer(),
	NWidget(WWT_PANEL, Colours::Grey, WID_MDP_INFO), SetMinimalSize(240, 0), SetFill(1, 0), EndContainer(),
	NWidget(NWID_HORIZONTAL),
		NWidget(WWT_PANEL, Colours::Grey),
			NWidget(NWID_VERTICAL), SetPadding(2),
				NWidget(NWID_HORIZONTAL),
					NWidget(NWID_SPACER), SetMinimalSize(22, 0),
					NWidget(WWT_TEXTBTN, Colours::Grey, WID_MDP_W), SetMinimalSize(22, 18), SetStringTip(STR_METRO_DISPATCH_W, STR_METRO_DISPATCH_WASD_TOOLTIP),
					NWidget(NWID_SPACER), SetMinimalSize(22, 0),
				EndContainer(),
				NWidget(NWID_HORIZONTAL),
					NWidget(WWT_TEXTBTN, Colours::Grey, WID_MDP_A), SetMinimalSize(22, 18), SetStringTip(STR_METRO_DISPATCH_A, STR_METRO_DISPATCH_WASD_TOOLTIP),
					NWidget(WWT_TEXTBTN, Colours::Grey, WID_MDP_S), SetMinimalSize(22, 18), SetStringTip(STR_METRO_DISPATCH_S, STR_METRO_DISPATCH_WASD_TOOLTIP),
					NWidget(WWT_TEXTBTN, Colours::Grey, WID_MDP_D), SetMinimalSize(22, 18), SetStringTip(STR_METRO_DISPATCH_D, STR_METRO_DISPATCH_WASD_TOOLTIP),
				EndContainer(),
			EndContainer(),
		EndContainer(),
		NWidget(NWID_VERTICAL, NWidContainerFlag::EqualSize),
			NWidget(NWID_HORIZONTAL, NWidContainerFlag::EqualSize),
				NWidget(WWT_TEXTBTN, Colours::Grey, WID_MDP_LOAD), SetFill(1, 1), SetStringTip(STR_METRO_DISPATCH_LOAD, STR_METRO_DISPATCH_LOAD_TOOLTIP),
				NWidget(WWT_TEXTBTN, Colours::Grey, WID_MDP_UNLOAD), SetFill(1, 1), SetStringTip(STR_METRO_DISPATCH_UNLOAD, STR_METRO_DISPATCH_UNLOAD_TOOLTIP),
			EndContainer(),
			NWidget(NWID_HORIZONTAL, NWidContainerFlag::EqualSize),
				NWidget(WWT_PUSHTXTBTN, Colours::Grey, WID_MDP_RED), SetFill(1, 1), SetStringTip(STR_METRO_DISPATCH_RED, STR_METRO_DISPATCH_RED_TOOLTIP),
				NWidget(WWT_PUSHTXTBTN, Colours::Grey, WID_MDP_EXIT), SetFill(1, 1), SetStringTip(STR_METRO_DISPATCH_EXIT, STR_METRO_DISPATCH_EXIT_TOOLTIP),
			EndContainer(),
		EndContainer(),
	EndContainer(),
};

static void Control(MetroDispatchAction action, int32_t value = 0)
{
	Command<Commands::MetroDispatchControl>::Post(STR_METRO_DISPATCH_ERR, _dispatch.vehicle, to_underlying(action), value);
	SetWindowDirty(WindowClass::MetroDispatcher, 0);
}

/** What the vehicle does now, in words. */
static std::string StatusText(const Vehicle *v)
{
	if (v->vehstatus.Test(VehState::Crashed)) return GetString(STR_METRO_DISPATCH_STATUS_CRASHED);
	if (v->current_order.IsAnyLoadingType()) {
		uint8_t percent = CalcPercentVehicleFilled(v, nullptr);
		if (_dispatch.free && v->current_order.GetLoadType() == OrderLoadType::NoLoad) return GetString(STR_METRO_DISPATCH_STATUS_UNLOADING, percent);
		return GetString(STR_METRO_DISPATCH_STATUS_LOADING, percent);
	}
	if (!_dispatch.free) return GetString(v->GetNumOrders() == 0 ? STR_METRO_DISPATCH_STATUS_NO_ORDERS : STR_METRO_DISPATCH_STATUS_ORDERS);
	if (_dispatch.air == MetroDispatchAir::Takeoff) return GetString(STR_METRO_DISPATCH_STATUS_TAKEOFF);
	if (_dispatch.air == MetroDispatchAir::Landing) return GetString(STR_METRO_DISPATCH_STATUS_LANDING, _dispatch.landing);
	if (_dispatch.service == MetroDispatchService::Load) return GetString(STR_METRO_DISPATCH_STATUS_WILL_LOAD);
	if (_dispatch.service == MetroDispatchService::Unload) return GetString(STR_METRO_DISPATCH_STATUS_WILL_UNLOAD);
	if (_dispatch.reverse) return GetString(STR_METRO_DISPATCH_STATUS_TURNING);
	if (_dispatch.drive && v->type == VehicleType::Train && v->GetDisplaySpeed() <= 10) {
		if (MetroPowerGetTraction(v) == 0) return GetString(STR_METRO_DISPATCH_STATUS_NO_POWER);
		switch (SignalAhead(Train::From(v))) {
			case 0: return GetString(Train::From(v)->flags.Test(VehicleRailFlag::Stuck) ? STR_METRO_DISPATCH_STATUS_WAY_TAKEN : STR_METRO_DISPATCH_STATUS_RED);
			case 2: return GetString(STR_METRO_DISPATCH_STATUS_ONE_WAY);
			case 3: return GetString(STR_METRO_DISPATCH_STATUS_TRACK_END);
			default: break;
		}
		if (Train::From(v)->flags.Test(VehicleRailFlag::Stuck) || IsWayTaken(Train::From(v))) return GetString(STR_METRO_DISPATCH_STATUS_WAY_TAKEN);
	}
	if (_dispatch.drive) return GetString(STR_METRO_DISPATCH_STATUS_DRIVING);
	return GetString(v->cur_speed > 0 ? STR_METRO_DISPATCH_STATUS_BRAKING : STR_METRO_DISPATCH_STATUS_STANDING);
}

/** Panel lines of the vehicle under control. */
static std::vector<std::string> PanelLines(const Vehicle *v)
{
	MetroUndergroundScope metro_scope(MetroIsUndergroundTrain(v));
	std::vector<std::string> lines;
	lines.push_back(GetString(STR_METRO_DISPATCH_SPEED, PackVelocity(v->GetDisplaySpeed(), v->type), PackVelocity(v->GetDisplayMaxSpeed(), v->type)));
	lines.push_back(StatusText(v));
	StationID here = StationHere(v);
	if (here != StationID::Invalid()) {
		lines.push_back(GetString(STR_METRO_DISPATCH_AT_STATION, here));
	} else if (!_dispatch.free && v->current_order.IsType(OT_GOTO_STATION) && Station::IsValidID(v->current_order.GetDestination().ToStationID())) {
		lines.push_back(GetString(STR_METRO_DISPATCH_NEXT_STATION, v->current_order.GetDestination().ToStationID()));
	} else {
		lines.push_back(GetString(STR_METRO_DISPATCH_NO_STATION));
	}
	if (v->type == VehicleType::Train) {
		int signal = SignalAhead(Train::From(v));
		static const StringID signals[] = { STR_METRO_DISPATCH_SIGNAL_NONE, STR_METRO_DISPATCH_SIGNAL_RED, STR_METRO_DISPATCH_SIGNAL_GREEN, STR_METRO_DISPATCH_SIGNAL_ONE_WAY, STR_METRO_DISPATCH_SIGNAL_NONE };
		lines.push_back(GetString(signals[signal + 1], RedSignalFine()));
	}
	if (_dispatch.fines > 0) lines.push_back(GetString(STR_METRO_DISPATCH_FINES, _dispatch.fines, _dispatch.fined));
	return lines;
}

struct MetroDispatcherWindow : Window {
	uint8_t mouse_keys = 0; ///< Direction button held with the mouse, #MetroDispatchKey bit.

	MetroDispatcherWindow(WindowDesc &desc, WindowNumber number) : Window(desc)
	{
		this->InitNested(number);
	}

	void Close(int data = 0) override
	{
		if (_dispatch.vehicle != VehicleID::Invalid()) {
			Window *main = GetMainWindow();
			if (main != nullptr && main->viewport != nullptr && main->viewport->follow_vehicle == _dispatch.vehicle) main->viewport->follow_vehicle = VehicleID::Invalid();
			if (Vehicle::IsValidID(_dispatch.vehicle)) {
				Command<Commands::MetroDispatchControl>::Post(_dispatch.vehicle, to_underlying(MetroDispatchAction::Stop), 0);
			} else {
				_dispatch = {};
			}
		}
		this->Window::Close(data);
	}

	std::string GetWidgetString(WidgetID widget, StringID stringid) const override
	{
		if (widget == WID_MDP_CAPTION) {
			if (Vehicle::IsValidID(_dispatch.vehicle)) return GetString(STR_METRO_DISPATCH_CAPTION_VEHICLE, _dispatch.vehicle);
			return GetString(STR_METRO_DISPATCH_CAPTION);
		}
		return this->Window::GetWidgetString(widget, stringid);
	}

	void UpdateWidgetSize(WidgetID widget, Dimension &size, const Dimension &padding, [[maybe_unused]] Dimension &fill, [[maybe_unused]] Dimension &resize) override
	{
		if (widget == WID_MDP_INFO) size.height = 5 * GetCharacterHeight(FontSize::Normal) + padding.height;
	}

	void OnPaint() override
	{
		const Vehicle *v = Vehicle::GetIfValid(_dispatch.vehicle);
		this->SetWidgetLoweredState(WID_MDP_AUTOPILOT, !_dispatch.free);
		this->SetWidgetLoweredState(WID_MDP_FREE, _dispatch.free);
		this->SetWidgetsDisabledState(!_dispatch.free, WID_MDP_W, WID_MDP_A, WID_MDP_S, WID_MDP_D, WID_MDP_LOAD, WID_MDP_UNLOAD);
		this->SetWidgetDisabledState(WID_MDP_RED, v == nullptr || v->type != VehicleType::Train);
		this->SetWidgetLoweredState(WID_MDP_W, (_dispatch.keys & MDK_W) != 0);
		this->SetWidgetLoweredState(WID_MDP_A, (_dispatch.keys & MDK_A) != 0);
		this->SetWidgetLoweredState(WID_MDP_S, (_dispatch.keys & MDK_S) != 0);
		this->SetWidgetLoweredState(WID_MDP_D, (_dispatch.keys & MDK_D) != 0);
		bool loading = _dispatch.free && v != nullptr && v->current_order.IsAnyLoadingType();
		bool unloading = loading && v->current_order.GetLoadType() == OrderLoadType::NoLoad;
		this->SetWidgetLoweredState(WID_MDP_LOAD, _dispatch.service == MetroDispatchService::Load || (loading && !unloading));
		this->SetWidgetLoweredState(WID_MDP_UNLOAD, _dispatch.service == MetroDispatchService::Unload || unloading);
		this->DrawWidgets();
	}

	void DrawWidget(const Rect &r, WidgetID widget) const override
	{
		if (widget != WID_MDP_INFO) return;
		const Vehicle *v = Vehicle::GetIfValid(_dispatch.vehicle);
		if (v == nullptr) return;
		Rect ir = r.Shrink(WidgetDimensions::scaled.framerect);
		for (const std::string &line : PanelLines(v)) ir.top = DrawStringMultiLine(ir, line);
	}

	/** Load or unload; asking again with the mouse takes it back. */
	void ToggleService(MetroDispatchService service)
	{
		Control(MetroDispatchAction::Service, to_underlying(_dispatch.service == service ? MetroDispatchService::None : service));
	}

	void OnClick([[maybe_unused]] Point pt, WidgetID widget, [[maybe_unused]] int click_count) override
	{
		switch (widget) {
			case WID_MDP_AUTOPILOT: if (_dispatch.free) Control(MetroDispatchAction::Mode, 0); break;
			case WID_MDP_FREE: if (!_dispatch.free) Control(MetroDispatchAction::Mode, 1); break;
			case WID_MDP_W: this->mouse_keys = MDK_W; break;
			case WID_MDP_A: this->mouse_keys = MDK_A; break;
			case WID_MDP_S: this->mouse_keys = MDK_S; break;
			case WID_MDP_D: this->mouse_keys = MDK_D; break;
			case WID_MDP_LOAD: this->ToggleService(MetroDispatchService::Load); break;
			case WID_MDP_UNLOAD: this->ToggleService(MetroDispatchService::Unload); break;
			case WID_MDP_RED: Control(MetroDispatchAction::PassRed); break;
			case WID_MDP_EXIT: this->Close(); break;
		}
	}

	EventState OnKeyPress([[maybe_unused]] char32_t key, uint16_t keycode) override
	{
		switch (keycode) {
			case 'F': Control(MetroDispatchAction::Mode, _dispatch.free ? 0 : 1); break;
			case 'R': this->OnClick({}, WID_MDP_RED, 1); break;
			case WKC_ESC: this->Close(); break;
			default: return EventState::NotHandled;
		}
		return EventState::Handled;
	}

	void OnRealtimeTick([[maybe_unused]] uint delta_ms) override
	{
		if (!Vehicle::IsValidID(_dispatch.vehicle)) {
			this->Close();
			return;
		}
		if (!_left_button_down) this->mouse_keys = 0;
		if (_dispatch.free) {
			uint8_t keys = this->mouse_keys | (EditBoxInGlobalFocus() ? 0 : _held_keys);
			if (keys != _dispatch.keys) {
				if (keys != 0) FollowControlled();
				Command<Commands::MetroDispatchControl>::Post(_dispatch.vehicle, to_underlying(MetroDispatchAction::Keys), keys);
			}
		}
		this->SetDirty();
	}

	/** Scrolling the map ends following: driving on brings the view back. */
	static void FollowControlled()
	{
		Window *main = GetMainWindow();
		if (main != nullptr && main->viewport != nullptr) main->viewport->follow_vehicle = _dispatch.vehicle;
	}
};

static WindowDesc _metro_dispatcher_desc(__FILE__, __LINE__,
	WindowPosition::Automatic, "metro_dispatcher", 0, 0,
	WindowClass::MetroDispatcher, WindowClass::None,
	{},
	_nested_metro_dispatcher_widgets
);

/** Direction key of a letter, 0 for the others. */
static uint8_t KeyOfLetter(uint letter)
{
	switch (letter) {
		case 'W': return MDK_W;
		case 'A': return MDK_A;
		case 'S': return MDK_S;
		case 'D': return MDK_D;
		default: return 0;
	}
}

/** A key of the keyboard goes down or up (from the video driver). Letter 0 with @p down false: all keys are up. */
void MetroDispatchHoldKey(uint letter, bool down)
{
	if (letter == 0) {
		_held_keys = 0;
	} else if (down) {
		if (!_ctrl_pressed) _held_keys |= KeyOfLetter(letter);
	} else {
		_held_keys &= ~KeyOfLetter(letter);
	}
}

/**
 * Keys of the free mode come before the hotkeys of all windows.
 * @return Whether the key belongs to the dispatcher.
 */
bool MetroDispatchHandleKey(uint16_t keycode)
{
	if (!_dispatch.free || FindWindowById(WindowClass::MetroDispatcher, 0) == nullptr) return false;
	if (keycode == 'L' || keycode == 'U') {
		auto service = keycode == 'L' ? MetroDispatchService::Load : MetroDispatchService::Unload;
		if (_dispatch.service != service) Control(MetroDispatchAction::Service, to_underlying(service)); // A held key repeats.
		return true;
	}
	return keycode < 0x100 && KeyOfLetter(keycode) != 0;
}

void MetroDispatchStart(VehicleID vehicle)
{
	Vehicle *v = Vehicle::GetIfValid(vehicle);
	if (v == nullptr) return;
	v = v->First();
	if (_dispatch.vehicle != VehicleID::Invalid() && _dispatch.vehicle != v->index) CloseWindowById(WindowClass::MetroDispatcher, 0);
	if (!Command<Commands::MetroDispatchControl>::Post(STR_METRO_DISPATCH_ERR, v->index, to_underlying(MetroDispatchAction::Start), 0)) return;
	Window *main = GetMainWindow();
	if (main != nullptr && main->viewport != nullptr) {
		ScrollMainWindowTo(v->x_pos, v->y_pos, v->z_pos, true);
		main->viewport->follow_vehicle = v->index;
	}
	if (FindWindowById(WindowClass::MetroDispatcher, 0) == nullptr) new MetroDispatcherWindow(_metro_dispatcher_desc, 0);
	SetWindowDirty(WindowClass::MetroDispatcher, 0);
}

/** Console "metro_dispatch [start <vehicle> | stop | auto | free | keys [wasd] | load | unload | red | run <ticks> | list | status]". */
bool ConMetroDispatch(std::span<std::string_view> argv)
{
	if (argv.size() < 2) {
		IConsolePrint(CC_HELP, "Metro mod dispatcher. Usage: metro_dispatch start <vehicle> | stop | auto | free | keys [letters of wasd held, none = released] | load | unload | red | run <ticks> | list | status");
		return true;
	}
	std::string_view cmd = argv[1];
	auto control = [&](MetroDispatchAction a, int32_t value = 0) {
		CommandCost ret = Command<Commands::MetroDispatchControl>::Do(DoCommandFlag::Execute, _dispatch.vehicle, to_underlying(a), value);
		if (ret.Succeeded() && ret.GetCost() != 0) SubtractMoneyFromCompany(_local_company, ret);
		IConsolePrint(ret.Succeeded() ? CC_INFO : CC_ERROR, "{}: {}, cost {}", cmd, ret.Succeeded() ? "done" : "failed", GetString(STR_JUST_CURRENCY_LONG, ret.GetCost()));
	};
	if (cmd == "start" && argv.size() > 2) {
		MetroDispatchStart(VehicleID(ParseInteger<uint32_t>(argv[2]).value_or(0)));
	} else if (cmd == "stop") {
		CloseWindowById(WindowClass::MetroDispatcher, 0);
		_dispatch = {};
	} else if (cmd == "auto") {
		control(MetroDispatchAction::Mode, 0);
	} else if (cmd == "free") {
		control(MetroDispatchAction::Mode, 1);
	} else if (cmd == "keys") {
		_held_keys = 0;
		if (argv.size() > 2) {
			for (char c : argv[2]) _held_keys |= KeyOfLetter(static_cast<uint>(c - 'a' + 'A'));
		}
		control(MetroDispatchAction::Keys, _held_keys);
	} else if (cmd == "load") {
		control(MetroDispatchAction::Service, to_underlying(MetroDispatchService::Load));
	} else if (cmd == "unload") {
		control(MetroDispatchAction::Service, to_underlying(MetroDispatchService::Unload));
	} else if (cmd == "red") {
		control(MetroDispatchAction::PassRed);
	} else if (cmd == "run" && argv.size() > 2) {
		/* Let the game run without a screen (tests): run <ticks>. */
		extern void StateGameLoop();
		Command<Commands::Pause>::Post(PauseMode::SaveLoad, false); // A game saved by hand is loaded with this pause; a script runs before it ends.
		for (uint i = ParseInteger<uint>(argv[2]).value_or(0); i > 0; i--) {
			/* After loading the game may wait for the link graph: give it time. */
			for (uint wait = 0; _pause_mode.Test(PauseMode::LinkGraph) && wait < 20000; wait++) {
				CSleep(1);
				StateGameLoop();
			}
			StateGameLoop();
		}
	} else if (cmd == "list") {
		for (const Vehicle *v : Vehicle::Iterate()) {
			if (v->owner == _local_company && v->IsPrimaryVehicle()) IConsolePrint(CC_INFO, "vehicle {} type {} '{}' at ({}, {}), speed {}, orders {}", v->index, to_underlying(v->type), GetString(STR_VEHICLE_NAME, v->index), v->x_pos / static_cast<int>(TILE_SIZE), v->y_pos / static_cast<int>(TILE_SIZE), v->GetDisplaySpeed(), v->GetNumOrders());
		}
	}
	const Vehicle *v = Vehicle::GetIfValid(_dispatch.vehicle);
	if (v == nullptr) {
		IConsolePrint(CC_INFO, "dispatcher: no vehicle");
		return true;
	}
	MetroUndergroundScope metro_scope(MetroIsUndergroundTrain(v));
	const Vehicle *front = v->GetMovingFront();
	StationID here = StationHere(v);
	IConsolePrint(CC_INFO, "dispatcher: vehicle {} '{}', {}, at ({}, {}) z {}, moving {}, speed {}, heading {}, drive {}, reverse {}, service {}, air {}, order {}, station {}, filled {}%, fines {}, status '{}'",
			v->index, GetString(STR_VEHICLE_NAME, v->index), _dispatch.free ? "free" : "autopilot", front->x_pos / static_cast<int>(TILE_SIZE), front->y_pos / static_cast<int>(TILE_SIZE), front->z_pos,
			to_underlying(MotionOf(v)), v->GetDisplaySpeed(), to_underlying(_dispatch.heading), _dispatch.drive, _dispatch.reverse, to_underlying(_dispatch.service), to_underlying(_dispatch.air),
			to_underlying(v->current_order.GetType()), here == StationID::Invalid() ? -1 : static_cast<int>(here.base()), CalcPercentVehicleFilled(v, nullptr), _dispatch.fines, StatusText(v));
	if (v->type == VehicleType::Train) {
		TileIndex tile = INVALID_TILE;
		int signal = SignalAhead(Train::From(v), &tile);
		IConsolePrint(CC_INFO, "signal ahead: {} at {}, stuck {}", signal, tile == INVALID_TILE ? std::string("-") : fmt::format("({}, {})", TileX(tile), TileY(tile)), Train::From(v)->flags.Test(VehicleRailFlag::Stuck));
	}
	return true;
}
