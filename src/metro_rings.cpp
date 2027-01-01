/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file metro_rings.cpp Metro mod: rings, named groups of towns and vehicles of all types that are commanded together. */

#include "stdafx.h"
#include "metro_rings.h"
#include "metro_rings_cmd.h"
#include "metro_letters.h"
#include "metro_overlay.h"
#include "command_func.h"
#include "company_base.h"
#include "company_func.h"
#include "console_func.h"
#include "date_func.h"
#include "console_type.h"
#include "gfx_func.h"
#include "order_base.h"
#include "station_base.h"
#include "string_func.h"
#include "strings_func.h"
#include "textbuf_gui.h"
#include "tilehighlight_func.h"
#include "town.h"
#include "vehicle_base.h"
#include "vehicle_cmd.h"
#include "vehicle_func.h"
#include "viewport_func.h"
#include "window_func.h"
#include "window_gui.h"
#include "vehicle_gui.h"
#include "core/container_func.hpp"
#include "core/string_consumer.hpp"
#include "core/backup_type.hpp"
#include "timer/timer.h"
#include "timer/timer_game_tick.h"
#include "timer/timer_window.h"
#include "table/sprites.h"
#include "table/strings.h"

#include <algorithm>

#include "safeguards.h"

std::vector<MetroRing> _metro_rings;

static constexpr uint METRO_RINGS_PER_COMPANY = 50;
static constexpr uint METRO_RING_CALL_TICKS = 64; ///< How often the vehicles without a way to a depot are called again.

void MetroRingsReset()
{
	_metro_rings.clear();
}

static MetroRing *FindRing(uint16_t id)
{
	auto it = std::ranges::find(_metro_rings, id, &MetroRing::id);
	return it == _metro_rings.end() ? nullptr : &*it;
}

const MetroRing *MetroRingGet(uint16_t id)
{
	return FindRing(id);
}

static void RingsChanged()
{
	InvalidateWindowClassesData(WindowClass::MetroRings);
	InvalidateWindowClassesData(WindowClass::MetroLetters);
}

void MetroRingsOnTownDeleted(TownID town)
{
	for (MetroRing &r : _metro_rings) std::erase(r.towns, town.base());
	RingsChanged();
}

void MetroRingsOnVehicleDeleted(VehicleID vehicle)
{
	bool changed = false;
	for (MetroRing &r : _metro_rings) {
		changed |= std::erase(r.vehicles, vehicle.base()) > 0;
		std::erase(r.called, vehicle.base());
	}
	if (changed) RingsChanged();
}

/** Autoreplace has put a new vehicle in the place of an old one. */
void MetroRingsOnVehicleReplaced(VehicleID from, VehicleID to)
{
	for (MetroRing &r : _metro_rings) {
		std::ranges::replace(r.vehicles, from.base(), to.base());
		std::ranges::replace(r.called, from.base(), to.base());
	}
	RingsChanged();
}

/** Towns of the stations in the orders of the vehicle, each once. */
std::vector<uint16_t> MetroVehicleTowns(const Vehicle *v)
{
	std::vector<uint16_t> towns;
	for (VehicleOrderID i = 0; i < v->GetNumOrders(); i++) {
		const Order *o = v->GetOrder(i);
		if (o == nullptr || !o->IsType(OT_GOTO_STATION)) continue;
		const Station *st = Station::GetIfValid(o->GetDestination().ToStationID());
		if (st != nullptr && st->town != nullptr) include(towns, st->town->index.base());
	}
	return towns;
}

static bool IsRingVehicle(const Vehicle *v, CompanyID company)
{
	return v != nullptr && v->type < VehicleType::CompanyEnd && v->IsPrimaryVehicle() && v->owner == company;
}

/** Whether the vehicle is on its way to a depot to stop there. */
static bool IsHeadingForDepot(const Vehicle *v)
{
	return v->current_order.IsType(OT_GOTO_DEPOT) && (v->current_order.GetDepotActionType() & ODATFB_HALT) != 0;
}

/**
 * Send the called vehicles of a ring to a depot. Those that find no way now, for example because
 * the depot can only be entered from another place of the ring, are asked again until they arrive.
 */
static void SendCalledVehicles(MetroRing &r)
{
	std::erase_if(r.called, [](uint32_t id) {
		const Vehicle *v = Vehicle::GetIfValid(id);
		return v == nullptr || v->IsStoppedInDepot() || v->vehstatus.Test(VehState::Crashed);
	});
	for (uint32_t id : r.called) {
		const Vehicle *v = Vehicle::Get(id);
		if (IsHeadingForDepot(v)) continue;
		if (Command<Commands::SendVehicleToDepot>::Do({}, v->index, DepotCommandFlag::DontCancel, TileIndex{}).Failed()) continue;
		Command<Commands::SendVehicleToDepot>::Do(DoCommandFlag::Execute, v->index, DepotCommandFlag::DontCancel, TileIndex{});
	}
}

static const IntervalTimer<TimerGameTick> _metro_rings_call({TimerGameTick::Priority::None, 1}, [](auto) {
	if (_state_ticks.base() % METRO_RING_CALL_TICKS != 0) return; // The time of a longer timer is not saved: it would differ in a network game.
	for (MetroRing &r : _metro_rings) {
		if (r.called.empty() || !Company::IsValidID(r.company)) continue;
		AutoRestoreBackup cur_company(_current_company, CompanyID{r.company});
		SendCalledVehicles(r);
	}
});

/** Edit or command a ring of the current company. */
CommandCost CmdMetroRingEdit(DoCommandFlags flags, uint8_t action, uint16_t ring, uint32_t value, const std::string &text)
{
	if (action >= to_underlying(MetroRingAction::End) || !Company::IsValidID(_current_company)) return CMD_ERROR;
	const MetroRingAction act = static_cast<MetroRingAction>(action);
	const bool exec = flags.Test(DoCommandFlag::Execute);

	if (act == MetroRingAction::Create || act == MetroRingAction::Rename) {
		if (text.empty() || Utf8StringLength(text) >= METRO_RING_NAME_CHARS) return CMD_ERROR;
	}
	if (act == MetroRingAction::Create) {
		if (std::ranges::count(_metro_rings, _current_company.base(), &MetroRing::company) >= METRO_RINGS_PER_COMPANY) return CMD_ERROR;
		uint16_t id = 1;
		for (const MetroRing &r : _metro_rings) id = std::max<uint16_t>(id, r.id + 1);
		if (id == UINT16_MAX) return CMD_ERROR;
		if (exec) {
			MetroRing &r = _metro_rings.emplace_back();
			r.id = id;
			r.company = _current_company.base();
			r.name = text;
			RingsChanged();
		}
		return CommandCost();
	}

	MetroRing *r = FindRing(ring);
	if (r == nullptr || r->company != _current_company.base()) return CMD_ERROR;

	switch (act) {
		case MetroRingAction::Delete:
			if (exec) std::erase_if(_metro_rings, [ring](const MetroRing &x) { return x.id == ring; });
			break;

		case MetroRingAction::Rename:
			if (exec) r->name = text;
			break;

		case MetroRingAction::AddTown:
			if (!Town::IsValidID(value)) return CMD_ERROR;
			if (exec) include(r->towns, static_cast<uint16_t>(value));
			break;

		case MetroRingAction::RemoveTown:
			if (exec) std::erase(r->towns, static_cast<uint16_t>(value));
			break;

		case MetroRingAction::AddVehicle: {
			const Vehicle *v = Vehicle::GetIfValid(value);
			if (!IsRingVehicle(v, _current_company)) return CMD_ERROR;
			if (exec) {
				include(r->vehicles, value);
				for (uint16_t town : MetroVehicleTowns(v)) include(r->towns, town);
			}
			break;
		}

		case MetroRingAction::RemoveVehicle:
			if (exec) {
				std::erase(r->vehicles, value);
				std::erase(r->called, value);
			}
			break;

		case MetroRingAction::Collect: {
			bool any = false;
			for (const Vehicle *v : Vehicle::Iterate()) {
				if (!IsRingVehicle(v, _current_company) || std::ranges::find(r->vehicles, v->index.base()) != r->vehicles.end()) continue;
				const std::vector<uint16_t> towns = MetroVehicleTowns(v);
				/* At least two towns: a bus inside one town does not run on the ring. */
				if (towns.size() < 2 || !std::ranges::all_of(towns, [r](uint16_t t) { return std::ranges::find(r->towns, t) != r->towns.end(); })) continue;
				any = true;
				if (exec) r->vehicles.push_back(v->index.base());
			}
			if (!any) return CommandCost(STR_METRO_RING_ERR_NOTHING_TO_COLLECT);
			break;
		}

		case MetroRingAction::ToDepot:
		case MetroRingAction::Resume: {
			bool any = false;
			for (uint32_t id : r->vehicles) {
				const Vehicle *v = Vehicle::GetIfValid(id);
				if (!IsRingVehicle(v, _current_company)) continue;
				if (act == MetroRingAction::ToDepot) {
					if (v->IsStoppedInDepot() || v->vehstatus.Test(VehState::Crashed) || std::ranges::find(r->called, id) != r->called.end()) continue;
					if (exec) r->called.push_back(id);
				} else if (v->IsStoppedInDepot()) {
					if (Command<Commands::StartStopVehicle>::Do(DoCommandFlags{flags}.Reset(DoCommandFlag::Execute), v->index, false).Failed()) continue;
					if (exec) Command<Commands::StartStopVehicle>::Do(flags, v->index, false);
				} else if (IsHeadingForDepot(v)) {
					if (exec) Command<Commands::SendVehicleToDepot>::Do(flags, v->index, DepotCommandFlag::Cancel, TileIndex{});
				} else if (std::ranges::find(r->called, id) == r->called.end()) {
					continue;
				}
				any = true;
			}
			if (exec) {
				if (act == MetroRingAction::ToDepot) {
					SendCalledVehicles(*r);
				} else {
					r->called.clear();
				}
			}
			if (!any) return CommandCost(act == MetroRingAction::ToDepot ? STR_METRO_RING_ERR_NONE_TO_DEPOT : STR_METRO_RING_ERR_NONE_TO_RESUME);
			break;
		}

		default: return CMD_ERROR;
	}
	if (exec) RingsChanged();
	return CommandCost();
}

/* ---------------------------------------------------------------------------------------------- */
/* Window                                                                                         */
/* ---------------------------------------------------------------------------------------------- */

enum MetroRingsWidgets : WidgetID {
	WID_MRG_LIST,           ///< Rings of the company.
	WID_MRG_LIST_SCROLL,
	WID_MRG_NEW,
	WID_MRG_RENAME,
	WID_MRG_DELETE,
	WID_MRG_SUMMARY,        ///< Where the vehicles of the ring are.
	WID_MRG_MEMBERS,        ///< Towns and vehicles of the ring.
	WID_MRG_MEMBERS_SCROLL,
	WID_MRG_ADD_TOWN,
	WID_MRG_ADD_VEHICLE,
	WID_MRG_COLLECT,
	WID_MRG_REMOVE,
	WID_MRG_TO_DEPOT,
	WID_MRG_RESUME,
	WID_MRG_WRITE,
};

static constexpr std::initializer_list<NWidgetPart> _nested_metro_rings_widgets = {
	NWidget(NWID_HORIZONTAL),
		NWidget(WWT_CLOSEBOX, Colours::Brown),
		NWidget(WWT_CAPTION, Colours::Brown), SetStringTip(STR_METRO_RING_CAPTION, STR_TOOLTIP_WINDOW_TITLE_DRAG_THIS),
		NWidget(WWT_SHADEBOX, Colours::Brown),
		NWidget(WWT_DEFSIZEBOX, Colours::Brown),
		NWidget(WWT_STICKYBOX, Colours::Brown),
	EndContainer(),
	NWidget(NWID_HORIZONTAL),
		NWidget(NWID_VERTICAL),
			NWidget(NWID_HORIZONTAL),
				NWidget(WWT_PANEL, Colours::Brown, WID_MRG_LIST), SetMinimalSize(130, 0), SetFill(0, 1), SetResize(0, 1), SetScrollbar(WID_MRG_LIST_SCROLL), SetToolTip(STR_METRO_RING_LIST_TOOLTIP), EndContainer(),
				NWidget(NWID_VSCROLLBAR, Colours::Brown, WID_MRG_LIST_SCROLL),
			EndContainer(),
			NWidget(WWT_PUSHTXTBTN, Colours::Brown, WID_MRG_NEW), SetFill(1, 0), SetStringTip(STR_METRO_RING_NEW, STR_METRO_RING_NEW_TOOLTIP),
			NWidget(NWID_HORIZONTAL, NWidContainerFlag::EqualSize),
				NWidget(WWT_PUSHTXTBTN, Colours::Brown, WID_MRG_RENAME), SetFill(1, 0), SetStringTip(STR_METRO_RING_RENAME, STR_METRO_RING_RENAME_TOOLTIP),
				NWidget(WWT_PUSHTXTBTN, Colours::Brown, WID_MRG_DELETE), SetFill(1, 0), SetStringTip(STR_METRO_RING_DELETE, STR_METRO_RING_DELETE_TOOLTIP),
			EndContainer(),
			NWidget(WWT_PUSHTXTBTN, Colours::Brown, WID_MRG_WRITE), SetFill(1, 0), SetStringTip(STR_METRO_RING_WRITE, STR_METRO_RING_WRITE_TOOLTIP),
		EndContainer(),
		NWidget(NWID_VERTICAL),
			NWidget(WWT_PANEL, Colours::Brown, WID_MRG_SUMMARY), SetMinimalSize(300, 0), SetFill(1, 0), SetResize(1, 0), EndContainer(),
			NWidget(NWID_HORIZONTAL),
				NWidget(WWT_PANEL, Colours::Brown, WID_MRG_MEMBERS), SetMinimalSize(300, 0), SetFill(1, 1), SetResize(1, 1), SetScrollbar(WID_MRG_MEMBERS_SCROLL), SetToolTip(STR_METRO_RING_MEMBERS_TOOLTIP), EndContainer(),
				NWidget(NWID_VSCROLLBAR, Colours::Brown, WID_MRG_MEMBERS_SCROLL),
			EndContainer(),
			NWidget(NWID_HORIZONTAL, NWidContainerFlag::EqualSize),
				NWidget(WWT_TEXTBTN, Colours::Brown, WID_MRG_ADD_TOWN), SetFill(1, 0), SetResize(1, 0), SetStringTip(STR_METRO_RING_ADD_TOWN, STR_METRO_RING_ADD_TOWN_TOOLTIP),
				NWidget(WWT_TEXTBTN, Colours::Brown, WID_MRG_ADD_VEHICLE), SetFill(1, 0), SetResize(1, 0), SetStringTip(STR_METRO_RING_ADD_VEHICLE, STR_METRO_RING_ADD_VEHICLE_TOOLTIP),
			EndContainer(),
			NWidget(NWID_HORIZONTAL, NWidContainerFlag::EqualSize),
				NWidget(WWT_PUSHTXTBTN, Colours::Brown, WID_MRG_COLLECT), SetFill(1, 0), SetResize(1, 0), SetStringTip(STR_METRO_RING_COLLECT, STR_METRO_RING_COLLECT_TOOLTIP),
				NWidget(WWT_PUSHTXTBTN, Colours::Brown, WID_MRG_REMOVE), SetFill(1, 0), SetResize(1, 0), SetStringTip(STR_METRO_RING_REMOVE, STR_METRO_RING_REMOVE_TOOLTIP),
			EndContainer(),
			NWidget(NWID_HORIZONTAL),
				NWidget(NWID_HORIZONTAL, NWidContainerFlag::EqualSize),
					NWidget(WWT_PUSHTXTBTN, Colours::Brown, WID_MRG_TO_DEPOT), SetFill(1, 0), SetResize(1, 0), SetStringTip(STR_METRO_RING_TO_DEPOT, STR_METRO_RING_TO_DEPOT_TOOLTIP),
					NWidget(WWT_PUSHTXTBTN, Colours::Brown, WID_MRG_RESUME), SetFill(1, 0), SetResize(1, 0), SetStringTip(STR_METRO_RING_RESUME, STR_METRO_RING_RESUME_TOOLTIP),
				EndContainer(),
				NWidget(WWT_RESIZEBOX, Colours::Brown),
			EndContainer(),
		EndContainer(),
	EndContainer(),
};

static constexpr uint METRO_RING_MEMBER_ROWS = 10;
static constexpr uint METRO_RING_LIST_ROWS = 8;

/** What a vehicle of a ring is doing. */
static StringID RingVehicleStatus(const MetroRing &r, const Vehicle *v)
{
	if (v->vehstatus.Test(VehState::Crashed)) return STR_METRO_RING_STATUS_CRASHED;
	if (v->IsStoppedInDepot()) return STR_METRO_RING_STATUS_IN_DEPOT;
	if (v->vehstatus.Test(VehState::Stopped)) return STR_METRO_RING_STATUS_STOPPED;
	if (IsHeadingForDepot(v)) return STR_METRO_RING_STATUS_TO_DEPOT;
	if (std::ranges::find(r.called, v->index.base()) != r.called.end()) return STR_METRO_RING_STATUS_CALLED;
	return STR_METRO_RING_STATUS_RUNNING;
}

struct MetroRingsWindow : Window {
	/** A row of the members: a town or a vehicle. */
	struct Row {
		bool is_town;
		uint32_t id;
		bool operator==(const Row &) const = default;
	};

	std::vector<uint16_t> rings;
	std::vector<Row> rows;
	uint16_t selected = 0;
	std::optional<Row> member;
	bool renaming = false;   ///< The text query is for the name of the selected ring, not of a new one.
	bool select_new = false; ///< A ring is being created: select it when it is there.
	Scrollbar *list_scroll = nullptr;
	Scrollbar *member_scroll = nullptr;

	MetroRingsWindow(WindowDesc &desc, WindowNumber number) : Window(desc)
	{
		this->CreateNestedTree();
		this->list_scroll = this->GetScrollbar(WID_MRG_LIST_SCROLL);
		this->member_scroll = this->GetScrollbar(WID_MRG_MEMBERS_SCROLL);
		this->FinishInitNested(number);
		this->owner = _local_company;
		this->Rebuild();
	}

	void Rebuild()
	{
		this->rings.clear();
		for (const MetroRing &r : _metro_rings) {
			if (r.company == _local_company.base()) this->rings.push_back(r.id);
		}
		if (this->select_new && !this->rings.empty() && this->rings.back() != this->selected) {
			this->selected = this->rings.back();
			this->select_new = false;
		}
		if (std::ranges::find(this->rings, this->selected) == this->rings.end()) this->selected = this->rings.empty() ? 0 : this->rings.front();
		this->rows.clear();
		if (const MetroRing *r = MetroRingGet(this->selected); r != nullptr) {
			for (uint16_t t : r->towns) this->rows.push_back({true, t});
			for (uint32_t v : r->vehicles) {
				if (Vehicle::IsValidID(v)) this->rows.push_back({false, v});
			}
			std::ranges::stable_sort(this->rows, [](const Row &a, const Row &b) {
				if (a.is_town != b.is_town) return a.is_town;
				if (a.is_town) return false;
				const Vehicle *va = Vehicle::Get(a.id), *vb = Vehicle::Get(b.id);
				return std::pair(va->type, va->unitnumber) < std::pair(vb->type, vb->unitnumber);
			});
		}
		if (this->member.has_value() && std::ranges::find(this->rows, *this->member) == this->rows.end()) this->member.reset();
		this->list_scroll->SetCount(this->rings.size());
		this->member_scroll->SetCount(this->rows.size());
		this->SetDirty();
	}

	void UpdateWidgetSize(WidgetID widget, Dimension &size, const Dimension &padding, [[maybe_unused]] Dimension &fill, Dimension &resize) override
	{
		const uint line = GetCharacterHeight(FontSize::Normal);
		switch (widget) {
			case WID_MRG_LIST: resize.height = line; size.height = METRO_RING_LIST_ROWS * line + padding.height; break;
			case WID_MRG_MEMBERS: resize.height = line; size.height = METRO_RING_MEMBER_ROWS * line + padding.height; break;
			case WID_MRG_SUMMARY: size.height = 2 * line + padding.height; break;
		}
	}

	void OnPaint() override
	{
		const MetroRing *r = MetroRingGet(this->selected);
		const bool own = _local_company == this->owner && Company::IsValidID(_local_company);
		this->SetWidgetDisabledState(WID_MRG_NEW, !own);
		for (WidgetID w : {WID_MRG_RENAME, WID_MRG_DELETE, WID_MRG_ADD_TOWN, WID_MRG_ADD_VEHICLE}) this->SetWidgetDisabledState(w, r == nullptr || !own);
		this->SetWidgetDisabledState(WID_MRG_WRITE, r == nullptr || r->towns.empty());
		this->SetWidgetDisabledState(WID_MRG_COLLECT, r == nullptr || r->towns.size() < 2 || !own);
		this->SetWidgetDisabledState(WID_MRG_REMOVE, !this->member.has_value() || !own);
		for (WidgetID w : {WID_MRG_TO_DEPOT, WID_MRG_RESUME}) this->SetWidgetDisabledState(w, r == nullptr || r->vehicles.empty() || !own);
		this->DrawWidgets();
	}

	void DrawWidget(const Rect &r, WidgetID widget) const override
	{
		Rect ir = r.Shrink(WidgetDimensions::scaled.framerect);
		const int line = GetCharacterHeight(FontSize::Normal);
		auto highlight = [&]() { GfxFillRect(r.left + 1, ir.top, r.right - 1, ir.top + line - 1, PixelColour{GetColourGradient(Colours::Brown, Shade::Lighter)}); };
		const MetroRing *ring = MetroRingGet(this->selected);
		switch (widget) {
			case WID_MRG_LIST: {
				if (this->rings.empty()) {
					DrawStringMultiLine(ir, STR_METRO_RING_NONE);
					break;
				}
				auto [first, last] = this->list_scroll->GetVisibleRangeIterators(this->rings);
				for (auto it = first; it != last; ++it) {
					const MetroRing *x = MetroRingGet(*it);
					if (x == nullptr) continue;
					if (*it == this->selected) highlight();
					DrawString(ir, GetString(STR_METRO_RING_ROW, x->name));
					ir.top += line;
				}
				break;
			}
			case WID_MRG_SUMMARY: {
				if (ring == nullptr) break;
				uint in_depot = 0, heading = 0, total = 0;
				for (uint32_t id : ring->vehicles) {
					const Vehicle *v = Vehicle::GetIfValid(id);
					if (v == nullptr) continue;
					total++;
					const StringID s = RingVehicleStatus(*ring, v);
					if (s == STR_METRO_RING_STATUS_IN_DEPOT) in_depot++;
					if (s == STR_METRO_RING_STATUS_TO_DEPOT || s == STR_METRO_RING_STATUS_CALLED) heading++;
				}
				DrawString(ir, GetString(STR_METRO_RING_SUMMARY, ring->towns.size(), total));
				ir.top += line;
				DrawString(ir, GetString(STR_METRO_RING_SUMMARY_DEPOT, in_depot, heading, total - in_depot - heading));
				break;
			}
			case WID_MRG_MEMBERS: {
				if (ring != nullptr && this->rows.empty()) DrawStringMultiLine(ir, STR_METRO_RING_EMPTY);
				auto [first, last] = this->member_scroll->GetVisibleRangeIterators(this->rows);
				for (auto it = first; it != last; ++it) {
					if (this->member == *it) highlight();
					if (it->is_town) {
						if (Town::IsValidID(it->id)) DrawString(ir, GetString(STR_METRO_RING_ROW_TOWN, it->id, Town::Get(it->id)->cache.population));
					} else if (const Vehicle *v = Vehicle::GetIfValid(it->id); v != nullptr && ring != nullptr) {
						DrawString(ir, GetString(STR_METRO_RING_ROW_VEHICLE, v->index, RingVehicleStatus(*ring, v)));
					}
					ir.top += line;
				}
				break;
			}
		}
	}

	void Edit(StringID error, MetroRingAction action, uint32_t value = 0, const std::string &text = {})
	{
		Command<Commands::MetroRingEdit>::Post(error, to_underlying(action), this->selected, value, text);
	}

	void OnClick([[maybe_unused]] Point pt, WidgetID widget, int click_count) override
	{
		switch (widget) {
			case WID_MRG_LIST: {
				auto it = this->list_scroll->GetScrolledItemFromWidget(this->rings, pt.y, this, WID_MRG_LIST, WidgetDimensions::scaled.framerect.top);
				if (it == this->rings.end() || *it == this->selected) break;
				this->selected = *it;
				this->member.reset();
				this->member_scroll->SetPosition(0);
				this->Rebuild();
				break;
			}
			case WID_MRG_MEMBERS: {
				auto it = this->member_scroll->GetScrolledItemFromWidget(this->rows, pt.y, this, WID_MRG_MEMBERS, WidgetDimensions::scaled.framerect.top);
				if (it == this->rows.end()) break;
				this->member = *it;
				if (click_count > 1) {
					if (it->is_town) {
						if (const Town *t = Town::GetIfValid(it->id); t != nullptr) ScrollMainWindowToTile(t->xy);
					} else if (const Vehicle *v = Vehicle::GetIfValid(it->id); v != nullptr) {
						ShowVehicleViewWindow(v);
					}
				}
				this->SetDirty();
				break;
			}
			case WID_MRG_NEW:
			case WID_MRG_RENAME: {
				this->renaming = widget == WID_MRG_RENAME;
				const MetroRing *r = MetroRingGet(this->selected);
				ShowQueryString(this->renaming && r != nullptr ? r->name : GetString(STR_METRO_RING_DEFAULT_NAME, this->rings.size() + 1), STR_METRO_RING_NAME_CAPTION, METRO_RING_NAME_CHARS, this, CS_ALPHANUMERAL, QueryStringFlag::LengthIsInChars);
				break;
			}
			case WID_MRG_DELETE: {
				const MetroRing *r = MetroRingGet(this->selected);
				if (r == nullptr) break;
				ShowQuery(GetEncodedString(STR_METRO_RING_CAPTION), GetEncodedString(STR_METRO_RING_DELETE_QUERY, r->name), this, [](Window *w, bool confirmed) {
					if (confirmed) static_cast<MetroRingsWindow *>(w)->Edit(STR_METRO_RING_ERR_EDIT, MetroRingAction::Delete);
				});
				break;
			}
			case WID_MRG_ADD_TOWN:
				HandlePlacePushButton(this, widget, SPR_CURSOR_TOWN, HT_RECT);
				break;
			case WID_MRG_ADD_VEHICLE:
				HandlePlacePushButton(this, widget, SPR_CURSOR_CLONE_TRAIN, HT_RECT | HT_VEHICLE);
				break;
			case WID_MRG_COLLECT: this->Edit(STR_METRO_RING_ERR_COLLECT, MetroRingAction::Collect); break;
			case WID_MRG_REMOVE:
				if (this->member.has_value()) this->Edit(STR_METRO_RING_ERR_EDIT, this->member->is_town ? MetroRingAction::RemoveTown : MetroRingAction::RemoveVehicle, this->member->id);
				break;
			case WID_MRG_TO_DEPOT: this->Edit(STR_METRO_RING_ERR_TO_DEPOT, MetroRingAction::ToDepot); break;
			case WID_MRG_RESUME: this->Edit(STR_METRO_RING_ERR_RESUME, MetroRingAction::Resume); break;
			case WID_MRG_WRITE:
				if (const MetroRing *r = MetroRingGet(this->selected); r != nullptr) ShowMetroLettersWindow(r->towns);
				break;
		}
	}

	void OnQueryTextFinished(std::optional<std::string> str) override
	{
		if (!str.has_value() || str->empty()) return;
		if (!this->renaming) this->select_new = true;
		this->Edit(STR_METRO_RING_ERR_EDIT, this->renaming ? MetroRingAction::Rename : MetroRingAction::Create, 0, *str);
	}

	void OnPlaceObject([[maybe_unused]] Point pt, TileIndex tile) override
	{
		if (!this->IsWidgetLowered(WID_MRG_ADD_TOWN)) return;
		if (const Town *t = ClosestTownFromTile(tile, UINT_MAX); t != nullptr) this->Edit(STR_METRO_RING_ERR_EDIT, MetroRingAction::AddTown, t->index.base());
	}

	bool OnVehicleSelect(const Vehicle *v) override
	{
		if (!this->IsWidgetLowered(WID_MRG_ADD_VEHICLE) || !IsRingVehicle(v, _local_company)) return false;
		this->Edit(STR_METRO_RING_ERR_EDIT, MetroRingAction::AddVehicle, v->index.base());
		return true;
	}

	bool OnVehicleSelect(VehicleList::const_iterator begin, VehicleList::const_iterator end) override
	{
		if (!this->IsWidgetLowered(WID_MRG_ADD_VEHICLE)) return false;
		for (auto it = begin; it != end; ++it) this->OnVehicleSelect(*it);
		return begin != end;
	}

	void OnPlaceObjectAbort() override
	{
		this->RaiseWidgetWhenLowered(WID_MRG_ADD_TOWN);
		this->RaiseWidgetWhenLowered(WID_MRG_ADD_VEHICLE);
		this->SetDirty();
	}

	void OnResize() override
	{
		this->list_scroll->SetCapacityFromWidget(this, WID_MRG_LIST, WidgetDimensions::scaled.framerect.Vertical());
		this->member_scroll->SetCapacityFromWidget(this, WID_MRG_MEMBERS, WidgetDimensions::scaled.framerect.Vertical());
	}

	/** The vehicles move on: refresh where they are. */
	const IntervalTimer<TimerWindow> refresh = {TimeType::Milliseconds(1000), [this](auto) {
		this->SetWidgetDirty(WID_MRG_SUMMARY);
		this->SetWidgetDirty(WID_MRG_MEMBERS);
	}};

	void OnInvalidateData([[maybe_unused]] int data = 0, [[maybe_unused]] bool gui_scope = true) override
	{
		if (gui_scope) this->Rebuild();
	}
};

static WindowDesc _metro_rings_desc(__FILE__, __LINE__,
	WindowPosition::Automatic, "metro_rings", 0, 0,
	WindowClass::MetroRings, WindowClass::None,
	{},
	_nested_metro_rings_widgets
);

void ShowMetroRingsWindow()
{
	if (!Company::IsValidID(_local_company)) return;
	AllocateWindowDescFront<MetroRingsWindow>(_metro_rings_desc, 0);
}

/* ---------------------------------------------------------------------------------------------- */
/* Console                                                                                        */
/* ---------------------------------------------------------------------------------------------- */

/** metro_rings list | window | <action number> <ring> <value> [text]. */
bool ConMetroRings(std::span<std::string_view> argv)
{
	if (argv.empty()) {
		IConsolePrint(CC_HELP, "Metro mod rings of towns and vehicles. Usage: 'metro_rings list|window|create <name>|delete <ring>|addtown|addvehicle|removetown|removevehicle <ring> <id>|collect|depot|resume <ring>'.");
		return true;
	}
	const std::string_view cmd = argv.size() > 1 ? argv[1] : "list";
	auto number = [&](size_t i) { return argv.size() > i ? ParseInteger<uint32_t>(argv[i]).value_or(UINT32_MAX) : UINT32_MAX; };
	static const std::pair<std::string_view, MetroRingAction> actions[] = {
		{"delete", MetroRingAction::Delete}, {"addtown", MetroRingAction::AddTown}, {"removetown", MetroRingAction::RemoveTown},
		{"addvehicle", MetroRingAction::AddVehicle}, {"removevehicle", MetroRingAction::RemoveVehicle}, {"collect", MetroRingAction::Collect},
		{"depot", MetroRingAction::ToDepot}, {"resume", MetroRingAction::Resume},
	};
	if (cmd == "window") {
		ShowMetroRingsWindow();
		return true;
	}
	if (cmd == "create" && argv.size() > 2) {
		IConsolePrint(CC_INFO, "create: {}", Command<Commands::MetroRingEdit>::Post(to_underlying(MetroRingAction::Create), 0, 0, std::string(argv[2])) ? "done" : "failed");
	}
	for (const auto &[name, action] : actions) {
		if (cmd == name) IConsolePrint(CC_INFO, "{}: {}", name, Command<Commands::MetroRingEdit>::Post(to_underlying(action), static_cast<uint16_t>(number(2)), number(3), {}) ? "done" : "failed");
	}
	for (const MetroRing &r : _metro_rings) {
		std::string towns, vehicles;
		for (uint16_t t : r.towns) towns += fmt::format(" {}", GetString(STR_TOWN_NAME, t));
		for (uint32_t id : r.vehicles) {
			if (const Vehicle *v = Vehicle::GetIfValid(id); v != nullptr) vehicles += fmt::format(" [{} {}]", GetString(STR_VEHICLE_NAME, v->index), GetString(RingVehicleStatus(r, v)));
		}
		IConsolePrint(CC_INFO, "ring {} '{}' company {}: {} towns:{}; {} vehicles:{}", r.id, r.name, r.company, r.towns.size(), towns, r.vehicles.size(), vehicles);
	}
	return true;
}
