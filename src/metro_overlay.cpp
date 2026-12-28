/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file metro_overlay.cpp Metro mod: the underground as full map tiles swapped into the map when needed. */

#include "stdafx.h"
#include "metro_overlay.h"
#include "transparency.h"
#include "command_type.h"
#include "base_station_base.h"
#include "clear_map.h"
#include "company_base.h"
#include "company_gui.h"
#include "rail.h"
#include "rail_map.h"
#include "rail_cmd.h"
#include "command_func.h"
#include "company_func.h"
#include "core/backup_type.hpp"
#include "tile_cmd.h"
#include "train.h"
#include "pathfinder/yapf/yapf_cache.h"
#include "signal_func.h"

#include "safeguards.h"

extern TransparencyOptions _metro_view_transparency; // metro_underground.cpp

std::unordered_map<uint32_t, MetroOverlayTile> _metro_overlay;
int _metro_overlay_depth = 0;

/** Swap one underground tile with the map; the height stays the surface one. */
static void SwapTile(TileIndex t, MetroOverlayTile &o)
{
	uint8_t height = _m[t].height;
	std::swap(_m[t], o.m);
	std::swap(_me[t], o.me);
	_m[t].height = height;
	o.m.height = height;
}

static void SwapAll()
{
	for (auto &[tile, o] : _metro_overlay) SwapTile(TileIndex{tile}, o);
	/* Path finder caches hold the tiles of the other world. */
	YapfNotifyTrackLayoutChange(INVALID_TILE, INVALID_TRACK);
}

MetroUndergroundScope::MetroUndergroundScope(bool condition) : active(condition && !_metro_overlay.empty())
{
	if (!this->active) return;
	if (_metro_overlay_depth == 0) {
		UpdateSignalsInBuffer(); // The waiting tiles are of the surface.
		SwapAll();
	}
	_metro_overlay_depth++;
}

MetroUndergroundScope::~MetroUndergroundScope()
{
	if (!this->active) return;
	if (_metro_overlay_depth == 1) {
		UpdateSignalsInBuffer(); // The waiting tiles are of the underground, the surface may have no track there.
		SwapAll();
	}
	_metro_overlay_depth--;
}

void MetroOverlayReset()
{
	assert(_metro_overlay_depth == 0);
	_metro_overlay.clear();
}

/**
 * Edit one underground tile with the map accessors: it is swapped into the map (a new one starts as clear land)
 * while @p edit runs; clear land afterwards means no underground tile.
 */
template <typename F>
static void EditOverlayTile(TileIndex t, F edit)
{
	assert(_metro_overlay_depth == 0);
	auto [it, inserted] = _metro_overlay.try_emplace(t.base());
	if (inserted) {
		it->second.m = _m[t];
		it->second.me = _me[t];
	}
	SwapTile(t, it->second);
	if (inserted) {
		MakeClear(t, ClearGround::Grass, 3);
		SB(_m[t].type, 2, 2, 0); // No bridge above in the underground.
	}
	edit(t);
	bool clear = IsTileType(t, TileType::Clear);
	SwapTile(t, it->second);
	if (clear) _metro_overlay.erase(it);
}

/** A new underground tile of clear land, for a vanilla command to build on while the underground is swapped in. */
void MetroOverlayPrepareBlank(TileIndex tile)
{
	assert(_metro_overlay_depth == 0);
	auto [it, inserted] = _metro_overlay.try_emplace(tile.base());
	if (!inserted) return;
	it->second.m = _m[tile];
	it->second.me = _me[tile];
	SwapTile(tile, it->second);
	MakeClear(tile, ClearGround::Grass, 3);
	SB(_m[tile].type, 2, 2, 0);
	SwapTile(tile, it->second);
}

/** Forget an underground tile that is (again) clear land. */
void MetroOverlayDropIfClear(TileIndex tile)
{
	auto it = _metro_overlay.find(tile.base());
	if (it != _metro_overlay.end() && GB(it->second.m.type, 4, 4) == to_underlying(TileType::Clear)) _metro_overlay.erase(it);
}

/** Add track pieces to the underground tile (a new one becomes plain rail of the metro). */
bool MetroOverlayAddTrack(TileIndex tile, uint8_t owner, uint8_t bits, RailType rt)
{
	bool ok = true;
	EditOverlayTile(tile, [&](TileIndex t) {
		TrackBits add = static_cast<TrackBits>(bits);
		if (IsTileType(t, TileType::Railway)) {
			if (!IsPlainRail(t)) {
				ok = false;
				return;
			}
			add &= ~GetTrackBits(t);
			SetTrackBits(t, GetTrackBits(t) | add);
			if (GetRailType(t) != rt) SetRailType(t, RAILTYPE_METRO_X); // Layers cross or meet here.
		} else {
			MakeRailNormal(t, Owner{owner}, add, rt);
		}
		if (Company *c = Company::GetIfValid(Owner{owner}); c != nullptr) {
			c->infrastructure.rail[GetRailType(t)] += CountBits(add);
			DirtyCompanyInfrastructureWindows(c->index);
		}
	});
	YapfNotifyTrackLayoutChange(tile, FindFirstTrack(static_cast<TrackBits>(bits)));
	return ok;
}

/** Remove track pieces from the underground tile; no track left, no tile. */
bool MetroOverlayRemoveTrack(TileIndex tile, uint8_t bits)
{
	if (!IsMetroOverlayTile(tile)) return false;
	if (MetroOverlayHasSignals(tile)) {
		MetroUndergroundScope scope;
		Backup<CompanyID> cur_company(_current_company, GetTileOwner(tile), FILE_LINE);
		for (Track track : SetTrackBitIterator(GetTrackBits(tile) & static_cast<TrackBits>(bits))) {
			if (HasSignals(tile) && HasSignalOnTrack(tile, track)) Command<Commands::RemoveSignal>::Do(DoCommandFlag::Execute, tile, track, RemoveSignalFlags::None);
		}
		cur_company.Restore();
	}
	bool ok = true;
	EditOverlayTile(tile, [&](TileIndex t) {
		if (!IsTileType(t, TileType::Railway) || !IsPlainRail(t)) {
			ok = false;
			return;
		}
		TrackBits remove = GetTrackBits(t) & static_cast<TrackBits>(bits);
		TrackBits left = GetTrackBits(t) & ~remove;
		Owner owner = GetTileOwner(t);
		RailType rt = GetRailType(t);
		if (left == TRACK_BIT_NONE) {
			MakeClear(t, ClearGround::Grass, 3);
		} else {
			SetTrackBits(t, left);
		}
		if (Company *c = Company::GetIfValid(owner); c != nullptr) {
			c->infrastructure.rail[rt] -= CountBits(remove);
			DirtyCompanyInfrastructureWindows(c->index);
		}
	});
	YapfNotifyTrackLayoutChange(tile, FindFirstTrack(static_cast<TrackBits>(bits)));
	return ok;
}

/** Saves before metro_underground v4: underground track was plain rail; @p layer_of gives the layer of a tile. */
void MetroOverlayConvertRailTypes(RailType (*rail_type_of)(TileIndex))
{
	for (auto &[tile, o] : _metro_overlay) {
		uint type = GB(o.m.type, 4, 4);
		bool rail = type == to_underlying(TileType::Railway) || (type == to_underlying(TileType::Station));
		if (!rail) continue;
		SB(o.me.m8, 0, 6, rail_type_of(TileIndex{tile}));
	}
}

/** Track pieces of the underground tile (plain rail), 0 for none. */
uint8_t MetroOverlayTrackBits(TileIndex tile)
{
	auto it = _metro_overlay.find(tile.base());
	if (it == _metro_overlay.end()) return 0;
	const Tile &m = it->second.m;
	if (GB(m.type, 4, 4) != to_underlying(TileType::Railway) || GB(m.m5, 6, 2) == 3) return 0;
	return GB(m.m5, 0, 6);
}

/** Whether the underground tile is a depot. */
bool MetroOverlayIsDepot(TileIndex tile)
{
	auto it = _metro_overlay.find(tile.base());
	return it != _metro_overlay.end() && GB(it->second.m.type, 4, 4) == to_underlying(TileType::Railway) && GB(it->second.m.m5, 6, 2) == 3;
}

/** Whether the underground tile has signals. */
bool MetroOverlayHasSignals(TileIndex tile)
{
	auto it = _metro_overlay.find(tile.base());
	return it != _metro_overlay.end() && GB(it->second.m.type, 4, 4) == to_underlying(TileType::Railway) && GB(it->second.m.m5, 6, 2) == 1;
}

/** Whether a train of the underground is on the tile. */
bool MetroOverlayHasTrainOn(TileIndex tile)
{
	for (const Train *v : Train::Iterate()) {
		if (v->tile == tile) return true;
	}
	return false;
}

/** After loading: the station spread (rect) of the stations with platforms under the ground. */
void MetroOverlayAfterLoadStationRects()
{
	for (const auto &[tile, o] : _metro_overlay) {
		if (GB(o.m.type, 4, 4) != to_underlying(TileType::Station)) continue;
		BaseStation *bst = BaseStation::GetIfValid(StationID{o.m.m2});
		if (bst != nullptr) bst->spread.Add(TileIndex{tile});
	}
}

/** Station of the underground tile, StationID::Invalid() if it is no station tile. */
StationID MetroOverlayStationIndex(TileIndex tile)
{
	auto it = _metro_overlay.find(tile.base());
	if (it == _metro_overlay.end() || GB(it->second.m.type, 4, 4) != to_underlying(TileType::Station)) return StationID::Invalid();
	return StationID{it->second.m.m2};
}

/** Whether the vehicle is under the ground (hidden in the surface view): only trains are, a road vehicle on the same tile drives above. */
bool MetroIsVehicleUnderground(const Vehicle *v)
{
	return MetroIsUndergroundTrain(v) && !IsMetroOverlayActive();
}

/** Whether the vehicle is a train of the metro: its tile is in the underground. */
bool MetroIsUndergroundTrain(const Vehicle *v)
{
	return v != nullptr && v->type == VehicleType::Train && IsMetroOverlayTile(v->tile);
}

/** After loading: the trains of the metro run on flat ground at height 0 (in older saves they followed the land above). */
void MetroOverlayAfterLoadTrains()
{
	for (Train *v : Train::Iterate()) {
		if (!IsMetroOverlayTile(v->tile)) continue;
		if (v->z_pos == 0 && !v->gv_flags.Any({GroundVehicleFlag::GoingUp, GroundVehicleFlag::GoingDown})) continue;
		v->z_pos = 0;
		v->gv_flags.Reset({GroundVehicleFlag::GoingUp, GroundVehicleFlag::GoingDown});
		static_cast<Vehicle *>(v)->UpdateViewport(false);
	}
}

bool _metro_overlay_drawing = false;

/** Draw the real underground tile (rails, signals, depot) in the underground view. */
void MetroOverlayDrawTile(TileInfo *ti)
{
	auto it = _metro_overlay.find(ti->tile.base());
	if (it == _metro_overlay.end() || _metro_overlay_depth != 0) return;
	SwapTile(ti->tile, it->second);
	TileInfo uti = *ti;
	/* Bare earth between the rails, no grass; only for this drawing. */
	const bool rail = IsPlainRailTile(ti->tile);
	const RailGroundType ground = rail ? GetRailGroundType(ti->tile) : RailGroundType::Barren;
	if (rail) SetRailGroundType(ti->tile, RailGroundType::Barren);
	/* The buildings of the surface are transparent in this view, the depots of the metro are not. */
	const TransparencyOptions transparency = _metro_view_transparency;
	_metro_view_transparency.Reset(TransparencyOption::Buildings);
	_metro_overlay_drawing = true;
	_tile_type_procs[GetTileType(ti->tile)]->draw_tile_proc(&uti, DrawTileProcParams{INT_MIN, false});
	_metro_overlay_drawing = false;
	_metro_view_transparency = transparency;
	if (rail) SetRailGroundType(ti->tile, ground);
	SwapTile(ti->tile, it->second);
}
