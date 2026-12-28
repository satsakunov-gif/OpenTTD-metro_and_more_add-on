/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/**
 * @file metro_lines.cpp Metro mod: the lines of the company as a diagram.
 * A line is all vehicles that go to the same stations in the same order, with common orders or without. Every departure notes how full the vehicle is and how long ago the
 * last one left; the window shows the stations, the load of each section and the interval, so the bottleneck is seen.
 */

#include "stdafx.h"
#include "metro_lines.h"
#include "metro_stations.h"
#include "company_base.h"
#include "company_func.h"
#include "date_func.h"
#include "gfx_func.h"
#include "group.h"
#include "order_base.h"
#include "station_base.h"
#include "station_func.h"
#include "strings_func.h"
#include "train.h"
#include "vehicle_base.h"
#include "vehicle_func.h"
#include "viewport_func.h"
#include "window_func.h"
#include "window_gui.h"
#include "zoom_func.h"
#include "timer/timer.h"
#include "timer/timer_game_calendar.h"
#include "timer/timer_window.h"
#include "table/strings.h"

#include "safeguards.h"

std::map<uint32_t, MetroLineStop> _metro_line_stops;

static constexpr uint METRO_LINES_BUSY_PERCENT = 60;  ///< From this load on a section is yellow ...
static constexpr uint METRO_LINES_FULL_PERCENT = 85;  ///< ... and from this on red.
static constexpr uint METRO_LINES_MAX_CHIPS = 12;     ///< Most other lines shown at a station.

/** Colours of the lines, one after another. */
static const Colours _metro_line_colours[] = {
	Colours::Red, Colours::Blue, Colours::Green, Colours::Yellow, Colours::Purple, Colours::Orange,
	Colours::LightBlue, Colours::Pink, Colours::Brown, Colours::White, Colours::DarkGreen, Colours::Mauve,
};

void MetroLinesReset()
{
	_metro_line_stops.clear();
}

/** Whether the vehicles stop at the station of the order. */
static bool IsStopOrder(const Order *o)
{
	return o->IsType(OT_GOTO_STATION) && (o->GetNonStopType() & ONSF_NO_STOP_AT_DESTINATION_STATION) == 0;
}

/** A vehicle leaves a station: note its load and the time since the last one. */
void MetroLinesOnDeparture(const Vehicle *v)
{
	const OrderList *list = v->orders;
	if (list == nullptr || list->GetNumOrders() == 0) return;
	const uint count = list->GetNumOrders();
	/* The order of this stop: the current one, or one before when the vehicle has already gone on to the next. */
	uint pos = v->cur_real_order_index;
	uint i = 0;
	for (; i < count; i++) {
		const uint p = (pos + count - i) % count;
		const Order *o = list->GetOrderAt(static_cast<VehicleOrderID>(p));
		if (IsStopOrder(o) && o->GetDestination().ToStationID() == v->last_station_visited) {
			pos = p;
			break;
		}
	}
	if (i == count) return; // A station on the way.

	const uint8_t load = CalcPercentVehicleFilled(v, nullptr);
	const int64_t now = _state_ticks.base();
	const uint16_t station = v->last_station_visited.base();
	auto [it, inserted] = _metro_line_stops.try_emplace(MetroLineStopKey(list->index.base(), static_cast<uint16_t>(pos)));
	MetroLineStop &stop = it->second;
	if (inserted || stop.station != station) {
		stop = {list->index.base(), static_cast<uint16_t>(pos), station, load, 0, now};
		return;
	}
	const uint32_t passed = static_cast<uint32_t>(Clamp<int64_t>(now - stop.last_tick, 1, UINT32_MAX / 4));
	stop.interval = stop.interval == 0 ? passed : (stop.interval * 3 + passed) / 4;
	stop.load = static_cast<uint8_t>((stop.load * 3 + load + 2) / 4);
	stop.last_tick = now;
}

static const IntervalTimer<TimerGameCalendar> _metro_lines_monthly({TimerGameCalendar::Trigger::Month, TimerGameCalendar::Priority::None}, [](auto) {
	/* Forget what no longer fits the orders. */
	std::erase_if(_metro_line_stops, [](const auto &it) {
		const OrderList *list = OrderList::GetIfValid(it.second.list);
		const Order *o = list == nullptr ? nullptr : list->GetOrderAt(it.second.order);
		return o == nullptr || !IsStopOrder(o) || o->GetDestination().ToStationID().base() != it.second.station;
	});
});

/* ---------------------------------------------------------------------------------------------- */
/* The lines as they are shown                                                                    */
/* ---------------------------------------------------------------------------------------------- */

/** One direction of a section. */
struct MetroLineFlow {
	int load = -1;     ///< Percent, -1 = not known yet.
	uint vehicles = 0; ///< On the way now.
};

struct MetroLineRow {
	StationID station = StationID::Invalid();
	uint32_t waiting = 0;            ///< Cargo of the line waiting here.
	uint standing = 0;               ///< Vehicles of the line loading here.
	std::vector<Colours> other;      ///< Other lines that stop here.
	MetroLineFlow down;              ///< Section below this station.
	MetroLineFlow up;                ///< The way back on it.
};

/** An order list that runs on the line. */
struct MetroLineMember {
	OrderListID list = OrderListID::Invalid();
	std::vector<uint> stops; ///< Positions of the stops in the order list, in the order of #MetroLine::stations.
};

/** Load and interval at a stop of all order lists of the line together. */
struct MetroLineData {
	int load = -1;         ///< Percent, -1 = not known yet.
	uint32_t interval = 0; ///< Ticks, 0 = not known yet.
};

struct MetroLine {
	std::vector<MetroLineMember> members;
	VehicleType type = VehicleType::Invalid;
	bool metro = false;
	Colours colour = Colours::Grey;
	std::string name;
	uint vehicles = 0;
	uint32_t interval = 0;           ///< Ticks, 0 = not known yet.
	int worst = -1;                  ///< Largest load of a section.
	std::vector<StationID> stations;
	std::vector<MetroLineData> data; ///< Of the stops at these stations.

	bool Contains(OrderListID list) const { return std::ranges::find(this->members, list, &MetroLineMember::list) != this->members.end(); }
};

/** Interval at one stop now: when no vehicle comes any more, it grows with the time that has passed. */
static uint32_t CurrentInterval(const MetroLineStop &stop)
{
	if (stop.interval == 0) return 0;
	const uint32_t passed = static_cast<uint32_t>(Clamp<int64_t>(_state_ticks.base() - stop.last_tick, 0, UINT32_MAX / 4));
	return passed > stop.interval * 2 ? passed : stop.interval;
}

/** Average load and common interval of all order lists at one stop. */
static MetroLineData CollectStop(const MetroLine &line, uint i)
{
	uint load = 0;
	uint known = 0;
	double departures = 0; // Per tick.
	int64_t first = INT64_MAX;
	int64_t last = 0;
	for (const MetroLineMember &member : line.members) {
		auto it = _metro_line_stops.find(MetroLineStopKey(member.list.base(), static_cast<uint16_t>(member.stops[i])));
		if (it == _metro_line_stops.end() || it->second.station != line.stations[i].base()) continue;
		load += it->second.load;
		known++;
		first = std::min(first, it->second.last_tick);
		last = std::max(last, it->second.last_tick);
		if (uint32_t interval = CurrentInterval(it->second); interval != 0) departures += 1.0 / interval;
	}
	/* No vehicle has been here twice yet: the time between the different ones, if they are enough to tell. */
	if (departures == 0 && known > 2 && known * 2 >= line.members.size() && last > first) departures = static_cast<double>(known - 1) / (last - first);
	return {known == 0 ? -1 : static_cast<int>(load / known), departures == 0 ? 0 : static_cast<uint32_t>(1.0 / departures + 0.5)};
}

/** The lines of the company: metro first, then the other vehicles. */
static std::vector<MetroLine> CollectLines(CompanyID company)
{
	std::vector<MetroLine> lines;
	std::map<std::pair<VehicleType, std::vector<StationID>>, size_t> known; ///< Line of these stations.
	for (const OrderList *list : OrderList::Iterate()) {
		const Vehicle *v = list->GetFirstSharedVehicle();
		if (v == nullptr || v->owner != company) continue;
		std::vector<uint> stops;
		std::vector<StationID> stations;
		for (uint i = 0; i < list->GetNumOrders(); i++) {
			const Order *o = list->GetOrderAt(static_cast<VehicleOrderID>(i));
			if (!IsStopOrder(o)) continue;
			const StationID station = o->GetDestination().ToStationID();
			if (!Station::IsValidID(station) || (!stations.empty() && stations.back() == station)) continue;
			stops.push_back(i);
			stations.push_back(station);
		}
		if (stations.size() > 1 && stations.front() == stations.back()) {
			stops.pop_back();
			stations.pop_back();
		}
		if (stations.size() < 2) continue;

		/* The orders of two vehicles of a line may begin at different stations: turn them to the same beginning. */
		std::vector<StationID> best = stations;
		size_t turn = 0;
		for (size_t i = 1; i < stations.size(); i++) {
			std::vector<StationID> turned = stations;
			std::ranges::rotate(turned, turned.begin() + i);
			if (turned < best) {
				best = std::move(turned);
				turn = i;
			}
		}
		std::ranges::rotate(stops, stops.begin() + turn);

		auto [it, inserted] = known.try_emplace({v->type, best}, lines.size());
		if (!inserted) {
			MetroLine &line = lines[it->second];
			line.members.push_back({list->index, std::move(stops)});
			line.vehicles += list->GetNumVehicles();
			continue;
		}
		MetroLine &line = lines.emplace_back();
		line.members.push_back({list->index, std::move(stops)});
		line.stations = std::move(best);
		line.type = v->type;
		line.vehicles = list->GetNumVehicles();
		line.metro = v->type == VehicleType::Train && std::ranges::any_of(line.stations, [](StationID s) { return MetroStationIsUnderground(Station::Get(s)); });
		line.name = v->group_id != DEFAULT_GROUP && Group::IsValidID(v->group_id) ? GetString(STR_GROUP_NAME, v->group_id) :
				GetString(STR_METRO_LINES_NAME, line.stations.front(), line.stations[line.stations.size() / 2]);
	}
	for (MetroLine &line : lines) {
		std::vector<uint32_t> intervals;
		for (uint i = 0; i < line.stations.size(); i++) {
			const MetroLineData &data = line.data.emplace_back(CollectStop(line, i));
			line.worst = std::max(line.worst, data.load);
			if (data.interval != 0) intervals.push_back(data.interval);
		}
		if (!intervals.empty()) {
			std::ranges::nth_element(intervals, intervals.begin() + intervals.size() / 2);
			line.interval = intervals[intervals.size() / 2];
		}
	}
	std::ranges::stable_sort(lines, [](const MetroLine &a, const MetroLine &b) {
		if (a.metro != b.metro) return a.metro;
		return a.type < b.type;
	});
	/* Only now, so that neighbours in the list differ. */
	for (size_t i = 0; i < lines.size(); i++) lines[i].colour = _metro_line_colours[i % std::size(_metro_line_colours)];
	return lines;
}

/**
 * The rows of the diagram. A line that goes back the way it came (A B C B) is shown once with both directions,
 * any other as a ring whose last section leads to the first station.
 */
static std::vector<MetroLineRow> BuildDiagram(const MetroLine &line, const std::vector<MetroLine> &lines, bool &ring)
{
	const uint n = static_cast<uint>(line.stations.size());
	uint start = 0;
	ring = true;
	if (n % 2 == 0) {
		for (uint r = 0; r < n && ring; r++) {
			bool back = true;
			for (uint i = 1; i < n / 2 && back; i++) back = line.stations[(r + i) % n] == line.stations[(r + n - i) % n];
			if (back) {
				ring = false;
				start = r;
			}
		}
	}

	std::vector<MetroLineRow> rows(ring ? n : n / 2 + 1);
	/* The row and the direction of the section that begins at a stop. */
	auto flow_of = [&](uint stop) -> MetroLineFlow & {
		const uint i = (stop + n - start) % n;
		return ring || i < n / 2 ? rows[i].down : rows[n - i - 1].up;
	};
	auto row_of = [&](uint stop) -> MetroLineRow & {
		const uint i = (stop + n - start) % n;
		return ring || i <= n / 2 ? rows[i] : rows[n - i];
	};

	CargoTypes cargoes{};
	for (const Vehicle *u = OrderList::Get(line.members.front().list)->GetFirstSharedVehicle(); u != nullptr; u = u->Next()) {
		if (u->cargo_cap > 0) cargoes.Set(u->cargo_type);
	}
	for (uint i = 0; i < n; i++) {
		MetroLineRow &row = row_of(i);
		if (row.station == StationID::Invalid()) {
			row.station = line.stations[i];
			const Station *st = Station::Get(row.station);
			for (CargoType c : cargoes) row.waiting += st->goods[c].CargoTotalCount();
			for (const MetroLine &other : lines) {
				if (&other != &line && row.other.size() < METRO_LINES_MAX_CHIPS && std::ranges::find(other.stations, row.station) != other.stations.end()) row.other.push_back(other.colour);
			}
		}
		flow_of(i).load = line.data[i].load;
	}

	/* Where the vehicles are: at a station or on the section to the stop they are going to. */
	for (const MetroLineMember &member : line.members) {
		const uint first = static_cast<uint>(std::ranges::min_element(member.stops) - member.stops.begin());
		for (const Vehicle *v = OrderList::Get(member.list)->GetFirstSharedVehicle(); v != nullptr; v = v->NextShared()) {
			if (v->IsStoppedInDepot()) continue;
			/* The next stop at or after the current order. */
			uint i = first;
			for (uint k = 0; k < n; k++) {
				const uint stop = (first + k) % n;
				if (member.stops[stop] < v->cur_real_order_index) continue;
				i = stop;
				break;
			}
			if (v->current_order.IsAnyLoadingType()) {
				for (uint k = 0; k < n; k++) {
					const uint stop = (i + n - k) % n;
					if (line.stations[stop] != v->last_station_visited) continue;
					row_of(stop).standing++;
					break;
				}
			} else {
				flow_of((i + n - 1) % n).vehicles++;
			}
		}
	}
	return rows;
}

static PixelColour GetLoadColour(int load)
{
	if (load < 0) return PC_GREY;
	if (load >= static_cast<int>(METRO_LINES_FULL_PERCENT)) return PC_RED;
	return load >= static_cast<int>(METRO_LINES_BUSY_PERCENT) ? PC_YELLOW : PC_GREEN;
}

static PixelColour GetLineColour(Colours colour)
{
	return GetColourGradient(colour, Shade::Light);
}

static std::string IntervalText(uint32_t ticks)
{
	if (ticks == 0) return GetString(STR_METRO_LINES_INTERVAL_UNKNOWN);
	if (_settings_time.time_in_minutes) return GetString(STR_METRO_LINES_INTERVAL_MINUTES, std::max<uint32_t>(1, (ticks + _settings_time.ticks_per_minute / 2) / _settings_time.ticks_per_minute));
	return GetString(STR_METRO_LINES_INTERVAL_DAYS, static_cast<uint64_t>(ticks) * 10 / (DAY_TICKS * DayLengthFactor()), 1);
}

/* ---------------------------------------------------------------------------------------------- */
/* Window                                                                                         */
/* ---------------------------------------------------------------------------------------------- */

enum MetroLinesWidgets : WidgetID {
	WID_MLN_LIST,           ///< Lines of the company.
	WID_MLN_LIST_SCROLL,
	WID_MLN_DIAGRAM,        ///< Stations and sections of the selected line.
	WID_MLN_DIAGRAM_SCROLL,
	WID_MLN_ADVICE,         ///< The most crowded section.
};

static constexpr std::initializer_list<NWidgetPart> _nested_metro_lines_widgets = {
	NWidget(NWID_HORIZONTAL),
		NWidget(WWT_CLOSEBOX, Colours::DarkGreen),
		NWidget(WWT_CAPTION, Colours::DarkGreen), SetStringTip(STR_METRO_LINES_CAPTION, STR_TOOLTIP_WINDOW_TITLE_DRAG_THIS),
		NWidget(WWT_SHADEBOX, Colours::DarkGreen),
		NWidget(WWT_DEFSIZEBOX, Colours::DarkGreen),
		NWidget(WWT_STICKYBOX, Colours::DarkGreen),
	EndContainer(),
	NWidget(NWID_HORIZONTAL),
		NWidget(WWT_PANEL, Colours::DarkGreen, WID_MLN_LIST), SetMinimalSize(360, 0), SetFill(1, 0), SetResize(1, 0), SetScrollbar(WID_MLN_LIST_SCROLL), SetToolTip(STR_METRO_LINES_LIST_TOOLTIP), EndContainer(),
		NWidget(NWID_VSCROLLBAR, Colours::DarkGreen, WID_MLN_LIST_SCROLL),
	EndContainer(),
	NWidget(NWID_HORIZONTAL),
		NWidget(WWT_PANEL, Colours::DarkGreen, WID_MLN_DIAGRAM), SetMinimalSize(360, 0), SetFill(1, 1), SetResize(1, 1), SetScrollbar(WID_MLN_DIAGRAM_SCROLL), SetToolTip(STR_METRO_LINES_DIAGRAM_TOOLTIP), EndContainer(),
		NWidget(NWID_VSCROLLBAR, Colours::DarkGreen, WID_MLN_DIAGRAM_SCROLL),
	EndContainer(),
	NWidget(NWID_HORIZONTAL),
		NWidget(WWT_PANEL, Colours::DarkGreen, WID_MLN_ADVICE), SetMinimalSize(360, 0), SetFill(1, 0), SetResize(1, 0), EndContainer(),
		NWidget(WWT_RESIZEBOX, Colours::DarkGreen),
	EndContainer(),
};

static constexpr uint METRO_LINES_LIST_ROWS = 5;
static constexpr uint METRO_LINES_DIAGRAM_ROWS = 7;

struct MetroLinesWindow : Window {
	std::vector<MetroLine> lines;
	std::vector<MetroLineRow> rows; ///< Diagram of the selected line.
	bool ring = false;
	OrderListID selected = OrderListID::Invalid();
	Scrollbar *list_scroll = nullptr;
	Scrollbar *diagram_scroll = nullptr;

	MetroLinesWindow(WindowDesc &desc, WindowNumber number) : Window(desc)
	{
		this->CreateNestedTree();
		this->list_scroll = this->GetScrollbar(WID_MLN_LIST_SCROLL);
		this->diagram_scroll = this->GetScrollbar(WID_MLN_DIAGRAM_SCROLL);
		this->FinishInitNested(number);
		this->owner = _local_company;
		this->Rebuild();
	}

	const MetroLine *GetSelected() const
	{
		auto it = std::ranges::find_if(this->lines, [this](const MetroLine &line) { return line.Contains(this->selected); });
		return it == this->lines.end() ? nullptr : &*it;
	}

	void Rebuild()
	{
		this->lines = CollectLines(_local_company);
		if (this->GetSelected() == nullptr) this->selected = this->lines.empty() ? OrderListID::Invalid() : this->lines.front().members.front().list;
		const MetroLine *line = this->GetSelected();
		this->rows = line == nullptr ? std::vector<MetroLineRow>{} : BuildDiagram(*line, this->lines, this->ring);
		this->list_scroll->SetCount(this->lines.size());
		this->diagram_scroll->SetCount(this->rows.size() + (this->ring && !this->rows.empty() ? 1 : 0));
		this->SetDirty();
	}

	void Select(OrderListID list)
	{
		if (std::ranges::none_of(this->lines, [list](const MetroLine &line) { return line.Contains(list); })) return;
		this->selected = list;
		this->diagram_scroll->SetPosition(0);
		this->Rebuild();
		this->list_scroll->ScrollTowards(static_cast<int>(this->GetSelected() - this->lines.data()));
	}

	/** The lines change while they are looked at. */
	const IntervalTimer<TimerWindow> refresh = {TimeType::Milliseconds(1000), [this](auto) {
		if (!this->IsShaded()) this->Rebuild();
	}};

	static int LineHeight() { return GetCharacterHeight(FontSize::Normal); }
	static int StationHeight() { return LineHeight() * 5 / 2; } ///< A station with the section below it.

	void UpdateWidgetSize(WidgetID widget, Dimension &size, const Dimension &padding, [[maybe_unused]] Dimension &fill, Dimension &resize) override
	{
		switch (widget) {
			case WID_MLN_LIST:
				resize.height = LineHeight();
				size.height = METRO_LINES_LIST_ROWS * resize.height + padding.height;
				break;
			case WID_MLN_DIAGRAM:
				resize.height = StationHeight();
				size.height = METRO_LINES_DIAGRAM_ROWS * resize.height + padding.height;
				break;
			case WID_MLN_ADVICE:
				size.height = 2 * LineHeight() + padding.height;
				break;
		}
	}

	static void DrawDisc(int x, int y, int radius, PixelColour colour)
	{
		for (int dy = -radius; dy <= radius; dy++) {
			int dx = 0;
			while ((dx + 1) * (dx + 1) + dy * dy <= radius * radius + radius / 2) dx++;
			GfxFillRect(x - dx, y + dy, x + dx, y + dy, colour);
		}
	}

	void DrawList(const Rect &r) const
	{
		Rect ir = r.Shrink(WidgetDimensions::scaled.framerect);
		if (this->lines.empty()) {
			DrawStringMultiLine(ir, STR_METRO_LINES_NONE);
			return;
		}
		const int line = LineHeight();
		const int chip = line * 2 / 3;
		auto [first, last] = this->list_scroll->GetVisibleRangeIterators(this->lines);
		for (auto it = first; it != last; ++it) {
			if (it->Contains(this->selected)) GfxFillRect(r.left + 1, ir.top, r.right - 1, ir.top + line - 1, PixelColour{GetColourGradient(Colours::DarkGreen, Shade::Lighter)});
			const int top = ir.top + (line - chip) / 2;
			GfxFillRect(ir.left, top, ir.left + chip * 2, top + chip - 1, GetLineColour(it->colour));
			std::string facts = GetString(it->worst < 0 ? STR_METRO_LINES_ROW_NO_LOAD : STR_METRO_LINES_ROW, it->vehicles, IntervalText(it->interval), std::max(it->worst, 0));
			const int width = GetStringBoundingBox(facts).width;
			DrawString(ir.right - width, ir.right, ir.top, facts, TextColour::Black, AlignmentH::ForceRight);
			DrawString(ir.left + chip * 2 + WidgetDimensions::scaled.hsep_wide, ir.right - width - WidgetDimensions::scaled.hsep_wide, ir.top, it->name, TextColour::Black);
			ir.top += line;
		}
	}

	void DrawDiagram(const Rect &r) const
	{
		const MetroLine *selected_line = this->GetSelected();
		if (selected_line == nullptr) return;
		const Rect ir = r.Shrink(WidgetDimensions::scaled.framerect);
		const int line = LineHeight();
		const int step = StationHeight();
		const int radius = std::max(3, line * 2 / 5);
		const int stroke = std::max(2, line / 4);
		const int x = ir.left + radius + stroke;
		const int text = x + radius + stroke + WidgetDimensions::scaled.hsep_wide;
		const PixelColour colour = GetLineColour(selected_line->colour);

		const size_t count = this->rows.size() + (this->ring ? 1 : 0);
		const size_t begin = this->diagram_scroll->GetPosition();
		const size_t end = std::min<size_t>(count, begin + this->diagram_scroll->GetCapacity());
		for (size_t i = begin; i < end; i++) {
			const bool closing = i == this->rows.size(); // The first station again, below a ring.
			const MetroLineRow &row = this->rows[closing ? 0 : i];
			const int top = ir.top + static_cast<int>(i - begin) * step;
			const int y = top + line / 2;
			if (!closing && i + 1 < count) {
				const int bottom = std::min(y + step, r.bottom - 1);
				if (this->ring) {
					GfxFillRect(x - stroke / 2, y, x + stroke / 2, bottom, GetLoadColour(row.down.load));
				} else {
					GfxFillRect(x - stroke, y, x - 1, bottom, GetLoadColour(row.down.load));
					GfxFillRect(x + 1, y, x + stroke, bottom, GetLoadColour(row.up.load));
				}
				auto describe = [](const MetroLineFlow &flow, bool up) {
					if (flow.load < 0) return GetString(up ? STR_METRO_LINES_FLOW_UP_UNKNOWN : STR_METRO_LINES_FLOW_DOWN_UNKNOWN, flow.vehicles);
					return GetString(up ? STR_METRO_LINES_FLOW_UP : STR_METRO_LINES_FLOW_DOWN, flow.load, flow.vehicles);
				};
				std::string flows = describe(row.down, false);
				if (!this->ring) flows += "    " + describe(row.up, true);
				DrawString(text, ir.right, top + line + line / 4, flows, TextColour::Black);
			}
			DrawDisc(x, y, radius, colour);
			DrawDisc(x, y, radius - std::max(1, radius / 2), row.standing > 0 && !closing ? PC_BLACK : PC_WHITE);

			int right = ir.right;
			if (!closing) {
				std::string waiting = GetString(row.standing > 0 ? STR_METRO_LINES_WAITING_STANDING : STR_METRO_LINES_WAITING, row.waiting, row.standing);
				right = DrawString(text, ir.right, top, waiting, TextColour::Black, AlignmentH::ForceRight) - WidgetDimensions::scaled.hsep_wide;
			}
			int name_end = DrawString(text, right, top, GetString(closing ? STR_METRO_LINES_STATION_AGAIN : STR_METRO_LINES_STATION, row.station), TextColour::White);
			const int chip = line / 2;
			for (Colours other : row.other) {
				if (closing || name_end + chip * 2 > right) break;
				name_end += chip / 2 + 1;
				GfxFillRect(name_end, y - chip / 2, name_end + chip - 1, y - chip / 2 + chip - 1, GetLineColour(other));
				name_end += chip;
			}
		}
	}

	/** The most crowded section in words. */
	void DrawAdvice(const Rect &r) const
	{
		const MetroLine *line = this->GetSelected();
		if (line == nullptr) return;
		const Rect ir = r.Shrink(WidgetDimensions::scaled.framerect);
		int worst = -1;
		uint at = 0;
		for (uint i = 0; i < line->data.size(); i++) {
			if (line->data[i].load > worst) {
				worst = line->data[i].load;
				at = i;
			}
		}
		if (worst < 0) {
			DrawStringMultiLine(ir, STR_METRO_LINES_NO_DATA);
			return;
		}
		const StringID advice = worst >= static_cast<int>(METRO_LINES_FULL_PERCENT) ? STR_METRO_LINES_ADVICE_FULL :
				(worst >= static_cast<int>(METRO_LINES_BUSY_PERCENT) ? STR_METRO_LINES_ADVICE_BUSY : STR_METRO_LINES_ADVICE_FREE);
		DrawStringMultiLine(ir, GetString(advice, line->stations[at], line->stations[(at + 1) % line->stations.size()], worst));
	}

	void DrawWidget(const Rect &r, WidgetID widget) const override
	{
		switch (widget) {
			case WID_MLN_LIST: this->DrawList(r); break;
			case WID_MLN_DIAGRAM: this->DrawDiagram(r); break;
			case WID_MLN_ADVICE: this->DrawAdvice(r); break;
		}
	}

	void OnClick(Point pt, WidgetID widget, [[maybe_unused]] int click_count) override
	{
		if (widget == WID_MLN_LIST) {
			auto it = this->list_scroll->GetScrolledItemFromWidget(this->lines, pt.y, this, WID_MLN_LIST, WidgetDimensions::scaled.framerect.top);
			if (it != this->lines.end()) this->Select(it->members.front().list);
		} else if (widget == WID_MLN_DIAGRAM && !this->rows.empty()) {
			const int row = this->diagram_scroll->GetScrolledRowFromWidget(pt.y, this, WID_MLN_DIAGRAM, WidgetDimensions::scaled.framerect.top, StationHeight());
			if (row == INT32_MAX || row > static_cast<int>(this->rows.size())) return;
			const Station *st = Station::GetIfValid(this->rows[row % this->rows.size()].station);
			if (st == nullptr) return;
			if (_ctrl_pressed) {
				ScrollMainWindowToTile(st->xy);
			} else {
				ShowStationViewWindow(st->index);
			}
		}
	}

	void OnResize() override
	{
		this->list_scroll->SetCapacityFromWidget(this, WID_MLN_LIST, WidgetDimensions::scaled.framerect.Vertical());
		this->diagram_scroll->SetCapacityFromWidget(this, WID_MLN_DIAGRAM, WidgetDimensions::scaled.framerect.Vertical());
	}
};

static WindowDesc _metro_lines_desc(__FILE__, __LINE__,
	WindowPosition::Automatic, "metro_lines", 0, 0,
	WindowClass::MetroLines, WindowClass::None,
	{},
	_nested_metro_lines_widgets
);

/** Open the diagram; with @p list on this line. */
void ShowMetroLinesWindow(OrderListID list)
{
	if (!Company::IsValidID(_local_company)) return;
	MetroLinesWindow *w = AllocateWindowDescFront<MetroLinesWindow, true>(_metro_lines_desc, 0);
	if (w != nullptr && list != OrderListID::Invalid()) w->Select(list);
}
