/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file metro_letters_sl.cpp Metro mod: saving and loading of the letters (MTLT), the memory of the mayors (MTCH) and the rings (MTRG, members in MTRM). */

#include "../stdafx.h"
#include "../metro_letters.h"
#include "../metro_rings.h"

#include "saveload.h"

#include <algorithm>

#include "../safeguards.h"

static const NamedSaveLoad _metro_letter_desc[] = {
	NSL("id",         SLE_VAR(MetroLetter, id,         SLE_UINT32)),
	NSL("group",      SLE_VAR(MetroLetter, group,      SLE_UINT32)),
	NSL("town",       SLE_VAR(MetroLetter, town,       SLE_UINT16)),
	NSL("state",      SLE_VAR(MetroLetter, state,      SLE_UINT8)),
	NSL("date",       SLE_VAR(MetroLetter, date,       SLE_INT32)),
	NSL("reply_date", SLE_VAR(MetroLetter, reply_date, SLE_INT32)),
	NSL("rating",     SLE_VAR(MetroLetter, rating,     SLE_INT16)),
	NSL("text",       SLE_SSTR(MetroLetter, text,      SLE_STR | SLF_ALLOW_CONTROL | SLF_ALLOW_NEWLINE)),
	NSL("reply",      SLE_SSTR(MetroLetter, reply,     SLE_STR | SLF_ALLOW_CONTROL | SLF_ALLOW_NEWLINE)),
};

static const NamedSaveLoad _metro_chronicle_desc[] = {
	NSL("town", SLE_VAR(MetroChronicleEntry, town,  SLE_UINT16)),
	NSL("date", SLE_VAR(MetroChronicleEntry, date,  SLE_INT32)),
	NSL("text", SLE_SSTR(MetroChronicleEntry, text, SLE_STR | SLF_ALLOW_CONTROL | SLF_ALLOW_NEWLINE)),
};

static const NamedSaveLoad _metro_ring_desc[] = {
	NSL("id",      SLE_VAR(MetroRing, id,      SLE_UINT16)),
	NSL("company", SLE_VAR(MetroRing, company, SLE_UINT8)),
	NSL("name",    SLE_SSTR(MetroRing, name,   SLE_STR | SLF_ALLOW_CONTROL)),
};

/** A town or vehicle of a ring in the save. */
struct MetroRingMemberRecord {
	uint16_t ring = 0;
	bool vehicle = false;
	uint32_t id = 0;
	bool called = false; ///< Called to a depot and not there yet.
};

static const NamedSaveLoad _metro_ring_member_desc[] = {
	NSL("ring",    SLE_VAR(MetroRingMemberRecord, ring,    SLE_UINT16)),
	NSL("vehicle", SLE_VAR(MetroRingMemberRecord, vehicle, SLE_BOOL)),
	NSL("id",      SLE_VAR(MetroRingMemberRecord, id,      SLE_UINT32)),
	NSL("called",  SLE_VAR(MetroRingMemberRecord, called,  SLE_BOOL)),
};

template <typename T>
static void SaveList(std::vector<T> &list, const NamedSaveLoadTable &desc)
{
	SaveLoadTableData slt = SlTableHeader(desc);
	int index = 0;
	for (T &item : list) {
		SlSetArrayIndex(index++);
		SlObjectSaveFiltered(&item, slt);
	}
}

template <typename T>
static void LoadList(std::vector<T> &list, const NamedSaveLoadTable &desc)
{
	SaveLoadTableData slt = SlTableHeaderOrRiff(desc);
	list.clear();
	while (SlIterateArray() != -1) SlObjectLoadFiltered(&list.emplace_back(), slt);
}

static void Save_MTLT() { SaveList(_metro_letters, _metro_letter_desc); }
static void Load_MTLT() { LoadList(_metro_letters, _metro_letter_desc); }
static void Save_MTCH() { SaveList(_metro_chronicle, _metro_chronicle_desc); }
static void Load_MTCH() { LoadList(_metro_chronicle, _metro_chronicle_desc); }
static void Save_MTRG() { SaveList(_metro_rings, _metro_ring_desc); }
static void Load_MTRG() { LoadList(_metro_rings, _metro_ring_desc); }

static void Save_MTRM()
{
	std::vector<MetroRingMemberRecord> members;
	for (const MetroRing &r : _metro_rings) {
		for (uint16_t t : r.towns) members.push_back({r.id, false, t});
		for (uint32_t v : r.vehicles) members.push_back({r.id, true, v, std::ranges::find(r.called, v) != r.called.end()});
	}
	SaveList(members, _metro_ring_member_desc);
}

static void Load_MTRM()
{
	std::vector<MetroRingMemberRecord> members;
	LoadList(members, _metro_ring_member_desc);
	for (const MetroRingMemberRecord &m : members) {
		for (MetroRing &r : _metro_rings) {
			if (r.id != m.ring) continue;
			if (m.vehicle) {
				r.vehicles.push_back(m.id);
				if (m.called) r.called.push_back(m.id);
			} else {
				r.towns.push_back(static_cast<uint16_t>(m.id));
			}
		}
	}
}

/** MTRG must come before MTRM. */
static const ChunkHandler metro_letters_chunk_handlers[] = {
	{ 'MTLT', Save_MTLT, Load_MTLT, nullptr, nullptr, ChunkType::Table },
	{ 'MTCH', Save_MTCH, Load_MTCH, nullptr, nullptr, ChunkType::Table },
	{ 'MTRG', Save_MTRG, Load_MTRG, nullptr, nullptr, ChunkType::Table },
	{ 'MTRM', Save_MTRM, Load_MTRM, nullptr, nullptr, ChunkType::Table },
};

extern const ChunkHandlerTable _metro_letters_chunk_handlers(metro_letters_chunk_handlers);
