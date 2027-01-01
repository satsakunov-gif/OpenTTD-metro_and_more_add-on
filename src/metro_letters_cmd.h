/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file metro_letters_cmd.h Metro mod: command of the letters to the mayors. */

#ifndef METRO_LETTERS_CMD_H
#define METRO_LETTERS_CMD_H

#include "command_type.h"

CommandCost CmdMetroLetterSend(DoCommandFlags flags, const std::string &towns, const std::string &text);

DEF_CMD_TUPLE_NT(Commands::MetroLetterSend, CmdMetroLetterSend, {}, CommandType::OtherManagement, CmdDataT<std::string, std::string>)

#endif /* METRO_LETTERS_CMD_H */
