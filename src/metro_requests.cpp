/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/**
 * @file metro_requests.cpp Metro mod: requests of the mayors.
 * The game lists what makes sense in the town now with exact conditions, the AI mayor chooses among them and finds the
 * words, and the game checks the result. The state is the same on all computers of a network game.
 */

#include "stdafx.h"
#include "metro_requests.h"
#include "metro_ai.h"
#include "metro_city.h"
#include "metro_civic.h"
#include "metro_letters.h"
#include "metro_town.h"
#include "metro_traffic.h"
#include "metro_underground.h"
#include "cargotype.h"
#include "company_base.h"
#include "company_func.h"
#include "console_func.h"
#include "date_func.h"
#include "news_func.h"
#include "station_base.h"
#include "strings_func.h"
#include "town.h"
#include "window_func.h"
#include "core/format.hpp"
#include "table/strings.h"

#include "safeguards.h"

std::vector<MetroTownRequest> _metro_requests;

static constexpr int32_t METRO_REQUEST_DAYS = 365;          ///< Time for a request.
static constexpr int METRO_REQUEST_RATING = 75;             ///< Rating for a request that was done.
static constexpr uint METRO_REQUEST_TREES = 10;
static constexpr uint METRO_REQUEST_SHARE_STEP = 15;        ///< More percent of the passengers than now ...
static constexpr uint METRO_REQUEST_SHARE_MAX = 80;         ///< ... but no more than this.
static constexpr uint METRO_REQUEST_RATING_STEP = 10;
static constexpr uint METRO_REQUEST_RATING_MAX = 75;
static constexpr uint METRO_REQUEST_JAM_MIN = 20;           ///< Weaker jams are no reason for a request.
static constexpr uint METRO_REQUEST_JAM_STEP = 10;

void MetroRequestsReset()
{
	_metro_requests.clear();
}

void MetroRequestsOnTownDeleted(TownID town)
{
	std::erase_if(_metro_requests, [town](const MetroTownRequest &r) {
		return r.town == town.base() || (r.type == to_underlying(MetroRequestType::NeighbourLine) && r.target == town.base());
	});
}

/** Share of the passengers of the town carried last month, in percent. */
static uint PassengerShare(const Town *t)
{
	uint32_t transported = 0, produced = 0;
	for (CargoType cargo : CargoSpec::town_production_cargo_mask[TownProductionEffect::Passengers]) {
		auto it = t->GetCargoSupplied(cargo);
		if (it == std::end(t->supplied)) continue;
		transported += it->history[LAST_MONTH].transported;
		produced += it->history[LAST_MONTH].production;
	}
	return produced == 0 ? 0 : std::min<uint>(100, transported * 100 / produced);
}

/** Average passenger rating of the stations of the company that belong to the town, in percent; 0 without any. */
static uint StationRating(const Town *t)
{
	const CompanyID company = MetroPlayerCompany();
	uint sum = 0, count = 0;
	for (const Station *st : Station::Iterate()) {
		if (st->owner != company || st->town != t) continue;
		for (CargoType cargo : CargoSpec::town_production_cargo_mask[TownProductionEffect::Passengers]) {
			if (!st->goods[cargo].HasRating()) continue;
			sum += st->goods[cargo].rating * 100 / 255;
			count++;
		}
	}
	return count == 0 ? 0 : sum / count;
}

/** Where the request stands now; for buildings and lines 1 when it is there. */
static uint32_t CurrentValue(const Town *t, MetroRequestType type, uint32_t target)
{
	switch (type) {
		case MetroRequestType::PassengerShare: return PassengerShare(t);
		case MetroRequestType::StationRating: return StationRating(t);
		case MetroRequestType::MetroStation: return MetroCompanyHasStationNear(TileIndex{target}) ? 1 : 0;
		case MetroRequestType::NeighbourLine: return Town::IsValidID(target) && MetroCompanyHasLineBetween(t->index.base(), static_cast<uint16_t>(target)) ? 1 : 0;
		case MetroRequestType::LessJams: return MetroTrafficGetCentreJamPercent(t->index);
		case MetroRequestType::Service: return CountMetroServices(t, static_cast<MetroServiceType>(target)) > 0 ? 1 : 0;
		default: return 0;
	}
}

static bool IsFulfilled(MetroRequestType type, uint32_t target, uint32_t value)
{
	switch (type) {
		case MetroRequestType::MetroStation:
		case MetroRequestType::NeighbourLine:
		case MetroRequestType::Service: return value != 0;
		case MetroRequestType::LessJams: return value <= target;
		default: return value >= target;
	}
}

/** Percentages change all the time: they count at the start of a month. */
static bool IsCheckedMonthly(MetroRequestType type)
{
	return type == MetroRequestType::PassengerShare || type == MetroRequestType::StationRating || type == MetroRequestType::LessJams;
}

/** What the mayor could ask for now: nothing impossible, nothing that is already there, nothing asked for twice. */
std::vector<MetroRequestOption> MetroRequestsOptions(const Town *t)
{
	std::vector<MetroRequestOption> options;
	auto add = [&](MetroRequestType type, uint32_t target, uint32_t value) {
		for (const MetroTownRequest &r : _metro_requests) {
			if (r.town == t->index.base() && r.type == to_underlying(type) && r.state == to_underlying(MetroRequestState::Open)) return;
		}
		options.push_back({type, target, value});
	};
	auto next_step = [](uint value, uint step, uint max) { return std::min((value + step + 4) / 5 * 5, max); };

	if (uint share = PassengerShare(t); share + 5 < METRO_REQUEST_SHARE_MAX) add(MetroRequestType::PassengerShare, next_step(share, METRO_REQUEST_SHARE_STEP, METRO_REQUEST_SHARE_MAX), share);
	if (uint rating = StationRating(t); rating > 0 && rating + 5 < METRO_REQUEST_RATING_MAX) add(MetroRequestType::StationRating, next_step(rating, METRO_REQUEST_RATING_STEP, METRO_REQUEST_RATING_MAX), rating);
	if (IsMetroLayerAvailable(1)) {
		/* The business districts first: people travel there. */
		const MetroDistrict *best = nullptr;
		for (const MetroDistrict &d : _metro_districts) {
			if (d.town != t->index.base() || MetroCompanyHasStationNear(TileIndex{d.tile})) continue;
			if (best == nullptr || (best->type != to_underlying(MetroDistrictType::Business) && d.type == to_underlying(MetroDistrictType::Business))) best = &d;
		}
		if (best != nullptr) add(MetroRequestType::MetroStation, best->tile, 0);
	}
	if (const Town *o = MetroFindNeighbourWithoutLine(t); o != nullptr) add(MetroRequestType::NeighbourLine, o->index.base(), 0);
	if (uint jam = MetroTrafficGetCentreJamPercent(t->index); jam >= METRO_REQUEST_JAM_MIN) add(MetroRequestType::LessJams, jam - METRO_REQUEST_JAM_STEP, jam);
	for (uint i = 0; i < METRO_CIVIC_SERVICE_COUNT; i++) {
		MetroServiceType type = static_cast<MetroServiceType>(i);
		if (t->cache.population < GetMetroServiceMinPopulation(type) || CountMetroServices(t, type) > 0) continue;
		add(MetroRequestType::Service, i, 0);
		break;
	}
	add(MetroRequestType::Trees, METRO_REQUEST_TREES, 0);
	return options;
}

/** Condition of a request for the AI, in English. */
std::string MetroRequestPrompt(const MetroRequestOption &o)
{
	switch (o.type) {
		case MetroRequestType::PassengerShare: return fmt::format("carry at least {}% of the passengers of the town (now {}%)", o.target, o.value);
		case MetroRequestType::StationRating: return fmt::format("raise the passenger rating of the company's stations to {}% (now {}%)", o.target, o.value);
		case MetroRequestType::MetroStation: {
			const Town *t = ClosestTownFromTile(TileIndex{o.target}, UINT_MAX);
			bool business = t != nullptr && GetMetroDistrictTypeAt(t, TileIndex{o.target}) == to_underlying(MetroDistrictType::Business);
			return fmt::format("build a metro station in the {} district that has none", business ? "business" : "residential");
		}
		case MetroRequestType::NeighbourLine: return fmt::format("open a line to the neighbour town {}", GetString(STR_TOWN_NAME, o.target));
		case MetroRequestType::LessJams: return fmt::format("reduce the traffic jams in the centre to {}% of lost speed (now {}%); more people in public transport means fewer cars", o.target, o.value);
		case MetroRequestType::Service: return fmt::format("build a {}", o.target == 0 ? "school" : (o.target == 1 ? "hospital" : "university"));
		default: return fmt::format("plant {} trees in the town", o.target);
	}
}

/** The request in the words of the game, when the AI has found none. */
std::string MetroRequestDefaultText(const MetroRequestOption &o)
{
	switch (o.type) {
		case MetroRequestType::PassengerShare: return GetString(STR_METRO_REQUEST_TEXT_SHARE, o.target);
		case MetroRequestType::StationRating: return GetString(STR_METRO_REQUEST_TEXT_RATING, o.target);
		case MetroRequestType::MetroStation: return GetString(STR_METRO_REQUEST_TEXT_STATION);
		case MetroRequestType::NeighbourLine: return GetString(STR_METRO_REQUEST_TEXT_LINE, o.target);
		case MetroRequestType::LessJams: return GetString(STR_METRO_REQUEST_TEXT_JAMS, o.target);
		case MetroRequestType::Service: return GetString(STR_METRO_REQUEST_TEXT_SERVICE, GetMetroServiceName(static_cast<MetroServiceType>(o.target)));
		default: return GetString(STR_METRO_REQUEST_TEXT_TREES, o.target);
	}
}

/** Progress of a request, for the player. */
static std::string ProgressText(const MetroTownRequest &r)
{
	switch (static_cast<MetroRequestType>(r.type)) {
		case MetroRequestType::PassengerShare: return GetString(STR_METRO_REQUEST_PROGRESS_SHARE, r.value, r.target);
		case MetroRequestType::StationRating: return GetString(STR_METRO_REQUEST_PROGRESS_RATING, r.value, r.target);
		case MetroRequestType::MetroStation: return GetString(STR_METRO_REQUEST_PROGRESS_STATION, TileX(TileIndex{r.target}), TileY(TileIndex{r.target}));
		case MetroRequestType::NeighbourLine: return GetString(STR_METRO_REQUEST_PROGRESS_LINE, r.target);
		case MetroRequestType::LessJams: return GetString(STR_METRO_REQUEST_PROGRESS_JAMS, r.value, r.target);
		case MetroRequestType::Service: return GetString(STR_METRO_REQUEST_PROGRESS_SERVICE, GetMetroServiceName(static_cast<MetroServiceType>(r.target)));
		default: return GetString(STR_METRO_REQUEST_PROGRESS_TREES, r.value, r.target);
	}
}

/** The words of the mayor, or those of the game in the language of this computer. */
static std::string RequestText(const MetroTownRequest &r)
{
	return r.text.empty() ? MetroRequestDefaultText({static_cast<MetroRequestType>(r.type), r.target, r.value}) : r.text;
}

/** Requests of the last time and what came of them, for the AI. */
std::string MetroRequestsHistoryPrompt(const Town *t)
{
	std::string out;
	for (const MetroTownRequest &r : _metro_requests) {
		if (r.town != t->index.base()) continue;
		std::string result;
		switch (static_cast<MetroRequestState>(r.state)) {
			case MetroRequestState::Done: result = "DONE by the company"; break;
			case MetroRequestState::Expired: result = "NOT done in time"; break;
			default: result = fmt::format("still open, {} days left", std::max(0, r.deadline - CalTime::CurDate().base())); break;
		}
		out += fmt::format(" [{}: {}]", MetroRequestPrompt({static_cast<MetroRequestType>(r.type), r.target, r.value}), result);
	}
	return out;
}

uint MetroRequestsCountOpen(const Town *t)
{
	return static_cast<uint>(std::ranges::count_if(_metro_requests, [&](const MetroTownRequest &r) { return r.town == t->index.base() && r.state == to_underlying(MetroRequestState::Open); }));
}

/** The mayor takes back an open request. */
bool MetroRequestsWithdraw(const Town *t, uint type)
{
	return std::erase_if(_metro_requests, [&](const MetroTownRequest &r) { return r.town == t->index.base() && r.type == type && r.state == to_underlying(MetroRequestState::Open); }) > 0;
}

/** A new review: the finished requests have been spoken about. */
void MetroRequestsClearClosed(const Town *t)
{
	std::erase_if(_metro_requests, [&](const MetroTownRequest &r) { return r.town == t->index.base() && r.state != to_underlying(MetroRequestState::Open); });
}

bool MetroRequestsAdd(const Town *t, uint8_t type, uint32_t target, std::string text)
{
	if (type >= to_underlying(MetroRequestType::End)) return false;
	const MetroRequestType rt = static_cast<MetroRequestType>(type);
	if (rt == MetroRequestType::MetroStation && target >= Map::Size()) return false;
	if (rt == MetroRequestType::NeighbourLine && !Town::IsValidID(target)) return false;
	if (rt == MetroRequestType::Service && target >= METRO_CIVIC_SERVICE_COUNT) return false;
	for (const MetroTownRequest &r : _metro_requests) {
		if (r.town == t->index.base() && r.type == type && r.state == to_underlying(MetroRequestState::Open)) return false;
	}
	MetroTownRequest &r = _metro_requests.emplace_back();
	r.town = t->index.base();
	r.type = type;
	r.target = target;
	r.value = CurrentValue(t, rt, target);
	r.given = CalTime::CurDate().base();
	r.deadline = r.given + METRO_REQUEST_DAYS;
	r.text = std::move(text);
	return true;
}

void MetroRequestsNoteTreePlanted(TownID town)
{
	for (MetroTownRequest &r : _metro_requests) {
		if (r.town == town.base() && r.type == to_underlying(MetroRequestType::Trees) && r.state == to_underlying(MetroRequestState::Open)) r.value++;
	}
}

/** Refresh and check the open requests. */
void MetroRequestsDaily(bool month_start)
{
	if (!Company::IsValidID(MetroPlayerCompany())) return;
	const int32_t today = CalTime::CurDate().base();
	for (MetroTownRequest &r : _metro_requests) {
		if (r.state != to_underlying(MetroRequestState::Open)) continue;
		Town *t = Town::GetIfValid(r.town);
		if (t == nullptr) continue;
		const MetroRequestType type = static_cast<MetroRequestType>(r.type);
		const uint32_t before = r.value;
		if (type != MetroRequestType::Trees) r.value = CurrentValue(t, type, r.target);
		if (IsFulfilled(type, r.target, r.value) && (month_start || !IsCheckedMonthly(type))) {
			r.state = to_underlying(MetroRequestState::Done);
			r.end_date = today;
			r.rating = static_cast<int16_t>(MetroAiChangeCompanyRating(t, METRO_REQUEST_RATING));
			MetroChronicleAdd(t, fmt::format("your request was fulfilled by the company: {}", MetroRequestPrompt({type, r.target, r.value})));
			if (_local_company == MetroPlayerCompany()) AddTileNewsItem(GetEncodedString(STR_METRO_REQUEST_NEWS_DONE, t->index, RequestText(r), r.rating), NewsType::General, t->xy);
		} else if (today > r.deadline) {
			r.state = to_underlying(MetroRequestState::Expired);
			MetroChronicleAdd(t, fmt::format("your request was not fulfilled in time: {}", MetroRequestPrompt({type, r.target, r.value})));
			r.end_date = today;
		} else if (r.value == before) {
			continue;
		}
		InvalidateWindowData(WindowClass::TownAuthority, t->index);
	}
}

/** Lines for the local authority window. */
std::vector<std::string> MetroRequestsGetLines(const Town *t)
{
	std::vector<std::string> lines;
	for (const MetroTownRequest &r : _metro_requests) {
		if (r.town != t->index.base()) continue;
		if (lines.empty()) lines.push_back(GetString(STR_METRO_REQUEST_HEADER));
		lines.push_back(GetString(STR_METRO_AI_NEED_ITEM, RequestText(r)));
		switch (static_cast<MetroRequestState>(r.state)) {
			case MetroRequestState::Done: lines.push_back(GetString(STR_METRO_REQUEST_STATUS_DONE, CalTime::Date{r.end_date}, r.rating)); break;
			case MetroRequestState::Expired: lines.push_back(GetString(STR_METRO_REQUEST_STATUS_EXPIRED, ProgressText(r))); break;
			default: lines.push_back(GetString(STR_METRO_REQUEST_STATUS_OPEN, ProgressText(r), CalTime::Date{r.deadline})); break;
		}
	}
	return lines;
}

void MetroRequestsConsoleList(const Town *t)
{
	for (const MetroRequestOption &o : MetroRequestsOptions(t)) IConsolePrint(CC_INFO, "possible: {}", MetroRequestPrompt(o));
	for (const MetroTownRequest &r : _metro_requests) {
		if (r.town == t->index.base()) IConsolePrint(CC_DEFAULT, "request: '{}', state {}, {}, rating {}", RequestText(r), r.state, ProgressText(r), r.rating);
	}
}
