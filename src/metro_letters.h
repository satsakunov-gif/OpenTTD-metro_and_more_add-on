/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file metro_letters.h Metro mod: letters of the player to the mayors, and what the mayors remember about the company. */

#ifndef METRO_LETTERS_H
#define METRO_LETTERS_H

#include "core/format.hpp"
#include "town_type.h"

#include <span>
#include <string>
#include <string_view>
#include <vector>

struct Town;

enum class MetroLetterState : uint8_t {
	Waiting,  ///< The mayor has not answered yet.
	Answered,
	Failed,   ///< No answer from the AI.
};

/** A letter to one mayor (saved in the MTLT chunk). */
struct MetroLetter {
	uint32_t id = 0;
	uint32_t group = 0;     ///< Id of the first letter of those sent together.
	uint16_t town = 0;
	uint8_t state = 0;      ///< #MetroLetterState.
	int32_t date = 0;
	int32_t reply_date = 0;
	int16_t rating = 0;     ///< Rating change that came with the answer.
	std::string text;
	std::string reply;
};

/** Something the mayors remember (saved in the MTCH chunk); in English, for the AI. */
struct MetroChronicleEntry {
	uint16_t town = 0;
	int32_t date = 0;
	std::string text;
};

extern std::vector<MetroLetter> _metro_letters;
extern std::vector<MetroChronicleEntry> _metro_chronicle;

static constexpr uint METRO_LETTER_MAX_CHARS = 500; ///< Longest letter, with the terminator.

void MetroLettersReset();
void MetroLettersOnTownDeleted(TownID town);
void MetroLettersDaily();
void MetroLetterApplyReply(uint32_t id, const std::string &json);
void MetroChronicleAdd(const Town *t, std::string text);
void MetroMayorAppendMemory(format_buffer &buf, const Town *t);
void ShowMetroLettersWindow(const std::vector<uint16_t> &towns = {});
bool ConMetroLetters(std::span<std::string_view> argv);

#endif /* METRO_LETTERS_H */
