/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file metro_ai_cmd.h Metro mod: command that brings the answers of the AI to all computers of a network game. */

#ifndef METRO_AI_CMD_H
#define METRO_AI_CMD_H

#include "command_type.h"

CommandCost CmdMetroAiAnswer(DoCommandFlags flags, uint8_t kind, uint32_t id, const std::string &json);

DEF_CMD_TUPLE_NT(Commands::MetroAiAnswer, CmdMetroAiAnswer, CMD_SERVER | CMD_SPECTATOR | CMD_NO_EST, CommandType::ServerSetting, CmdDataT<uint8_t, uint32_t, std::string>)

#endif /* METRO_AI_CMD_H */
