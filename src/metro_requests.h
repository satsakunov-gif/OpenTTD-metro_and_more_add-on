/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file metro_requests.h Metro mod: requests of the mayors. The game decides what can be asked and whether it is done; the AI only chooses and words it. */

#ifndef METRO_REQUESTS_H
#define METRO_REQUESTS_H

#include "town_type.h"

#include <string>
#include <vector>

struct Town;

/** What a mayor may ask for. */
enum class MetroRequestType : uint8_t {
	PassengerShare, ///< Carry at least #target percent of the passengers of the town.
	StationRating,  ///< Average passenger rating of the stations of the company in the town of at least #target percent.
	MetroStation,   ///< An underground station near the centre of the district at tile #target.
	NeighbourLine,  ///< A line to the town #target.
	LessJams,       ///< At most #target percent of speed lost in the town centre.
	Service,        ///< Build the town service #target.
	Trees,          ///< Plant #target trees in the town.
	End,
};

enum class MetroRequestState : uint8_t { Open, Done, Expired };

/** A request of a mayor (saved in the MTRQ chunk). */
struct MetroTownRequest {
	uint16_t town = 0;
	uint8_t type = 0;     ///< #MetroRequestType.
	uint8_t state = 0;    ///< #MetroRequestState.
	uint32_t target = 0;
	uint32_t value = 0;   ///< Where it stands: percent, or trees planted; refreshed daily.
	int32_t given = 0;    ///< Date of the request.
	int32_t deadline = 0;
	int32_t end_date = 0; ///< Date of the result.
	int16_t rating = 0;   ///< Rating change when it was done.
	std::string text;     ///< In the words of the mayor; empty: in the words of the game.
};

/** Something the mayor could ask for now. */
struct MetroRequestOption {
	MetroRequestType type;
	uint32_t target;
	uint32_t value;
};

extern std::vector<MetroTownRequest> _metro_requests;

void MetroRequestsReset();
void MetroRequestsOnTownDeleted(TownID town);
void MetroRequestsNoteTreePlanted(TownID town);
void MetroRequestsDaily(bool month_start);
std::vector<MetroRequestOption> MetroRequestsOptions(const Town *t);
std::string MetroRequestPrompt(const MetroRequestOption &option);
std::string MetroRequestDefaultText(const MetroRequestOption &option);
std::string MetroRequestsHistoryPrompt(const Town *t);
bool MetroRequestsWithdraw(const Town *t, uint type);
uint MetroRequestsCountOpen(const Town *t);
void MetroRequestsClearClosed(const Town *t);
bool MetroRequestsAdd(const Town *t, uint8_t type, uint32_t target, std::string text);
std::vector<std::string> MetroRequestsGetLines(const Town *t);
void MetroRequestsConsoleList(const Town *t);

#endif /* METRO_REQUESTS_H */
