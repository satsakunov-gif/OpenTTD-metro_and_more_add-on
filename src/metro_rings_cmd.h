/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file metro_rings_cmd.h Metro mod: command of the rings. */

#ifndef METRO_RINGS_CMD_H
#define METRO_RINGS_CMD_H

#include "command_type.h"

CommandCost CmdMetroRingEdit(DoCommandFlags flags, uint8_t action, uint16_t ring, uint32_t value, const std::string &text);

DEF_CMD_TUPLE_NT(Commands::MetroRingEdit, CmdMetroRingEdit, {}, CommandType::VehicleManagement, CmdDataT<uint8_t, uint16_t, uint32_t, std::string>)

#endif /* METRO_RINGS_CMD_H */
