/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file metro_underground_cmd.h Command definitions of the metro mod underground. */

#ifndef METRO_UNDERGROUND_CMD_H
#define METRO_UNDERGROUND_CMD_H

#include "command_type.h"
#include "track_type.h"
#include "direction_type.h"
#include "station_type.h"

CommandCost CmdMetroUpgradeStation(DoCommandFlags flags, TileIndex tile);
CommandCost CmdMetroBuildExtraEntrance(DoCommandFlags flags, TileIndex tile, bool remove);

DEF_CMD_TUPLE(Commands::MetroBuildUndergroundTrack, CmdMetroBuildUndergroundTrack, CMD_AUTO,                CommandType::LandscapeConstruction, CmdDataT<TileIndex, uint8_t, Track, bool>)
DEF_CMD_TUPLE(Commands::MetroClearUnderground,     CmdMetroClearUnderground,      CMD_NO_TEST,             CommandType::LandscapeConstruction, CmdDataT<TileIndex, uint8_t, bool>) // pieces removed together make the cost of test and execution differ
DEF_CMD_TUPLE(Commands::MetroBuildIncline,          CmdMetroBuildIncline,          CMD_AUTO,                CommandType::LandscapeConstruction, CmdDataT<TileIndex, uint8_t>)
DEF_CMD_TUPLE(Commands::MetroBuildUndergroundDepot, CmdMetroBuildUndergroundDepot, CMD_AUTO,                CommandType::LandscapeConstruction, CmdDataT<uint8_t, DiagDirection, bool>)
DEF_CMD_TUPLE(Commands::MetroBuildUndergroundStation, CmdMetroBuildUndergroundStation, CMD_AUTO,              CommandType::LandscapeConstruction, CmdDataT<uint8_t, Axis, uint8_t, uint8_t, StationID>)
DEF_CMD_TUPLE(Commands::MetroRemoveUndergroundStation, CmdMetroRemoveUndergroundStation, CMD_AUTO,            CommandType::LandscapeConstruction, CmdDataT<TileIndex, uint8_t, bool>)
DEF_CMD_TUPLE(Commands::MetroBuildTransformer,  CmdMetroBuildTransformer,  CMD_AUTO,                CommandType::LandscapeConstruction, CmdDataT<DiagDirection>)
DEF_CMD_TUPLE(Commands::MetroUpgradeStation,    CmdMetroUpgradeStation,    {},                      CommandType::LandscapeConstruction, CmdDataT<>)
DEF_CMD_TUPLE(Commands::MetroBuildExtraEntrance, CmdMetroBuildExtraEntrance, {},                    CommandType::LandscapeConstruction, CmdDataT<bool>)
DEF_CMD_TUPLE(Commands::MetroBuildEntrance,         CmdMetroBuildEntrance,         CMD_NO_WATER | CMD_AUTO, CommandType::LandscapeConstruction, CmdDataT<uint8_t>)

#endif /* METRO_UNDERGROUND_CMD_H */
