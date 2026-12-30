/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/**
 * @file metro_cinema.cpp Metro mod: cinema camera (decisions of the user).
 *
 * The camera smoothly follows a vehicle, trailing it along its motion. Modes: "follow" (one vehicle) and "auto" (every
 * 10..20 seconds the camera goes by itself to another random vehicle of the player). It starts from the "Cinema" button of
 * a vehicle window (that vehicle) or Ctrl+K (auto). H hides the interface (a full screen view over all windows), Esc ends
 * it. Everything is on the user interface side: nothing is saved and the game is not touched. Numbers:
 * table/metro_cinema_tables.h.
 */

#include "stdafx.h"
#include "metro_cinema.h"
#include "metro_overlay.h"
#include "metro_underground.h"
#include "train.h"
#include "vehicle_base.h"
#include "company_func.h"
#include "console_func.h"
#include "console_type.h"
#include "gfx_func.h"
#include "strings_func.h"
#include "viewport_func.h"
#include "window_func.h"
#include "window_gui.h"
#include "zoom_func.h"
#include "core/random_func.hpp"
#include "core/string_consumer.hpp"
#include "table/strings.h"
#include "table/metro_cinema_tables.h"

#include <cmath>

#include "safeguards.h"

/** Mode of the camera. */
enum class CinemaMode : uint8_t {
	Follow, ///< One vehicle.
	Auto,   ///< Another random vehicle of the player every now and then.
};

static bool _cinema_active = false;
static CinemaMode _cinema_mode = CinemaMode::Auto;
static VehicleID _cinema_vehicle = VehicleID::Invalid(); ///< What the camera follows.
static double _cam_x = 0, _cam_y = 0, _cam_z = 0;       ///< Where the camera looks now (world pixels).
static bool _cam_valid = false;
static int32_t _switch_ms = 0;                          ///< Auto mode: time left on the current vehicle.
static bool _cinema_hidden = false;                     ///< The interface is hidden (full screen view).
static uint32_t _hint_ms = 0;                           ///< Time left to show the key hint on the full screen view.
static bool _cinema_turned_underground = false;         ///< The camera switched the underground view on.

bool MetroCinemaIsActive()
{
	return _cinema_active;
}

/* ---------------------------------------------------------------------------------------------- */
/* Targets                                                                                        */
/* ---------------------------------------------------------------------------------------------- */

/** The vehicle the camera follows, or nullptr if it is gone. */
static const Vehicle *GetTarget()
{
	const Vehicle *v = Vehicle::GetIfValid(_cinema_vehicle);
	return v != nullptr && v->IsPrimaryVehicle() && !v->vehstatus.Test(VehState::Crashed) ? v : nullptr;
}

/** Choose another random vehicle of the player, one that moves if there is any; false if the player has none outside the depots. */
static bool PickRandomTarget()
{
	std::vector<VehicleID> moving, standing;
	for (const Vehicle *v : Vehicle::Iterate()) {
		if (v->owner != _local_company || !v->IsPrimaryVehicle() || v->vehstatus.Test(VehState::Crashed) || v->IsChainInDepot() || v->index == _cinema_vehicle) continue;
		(v->cur_speed > 0 && !v->vehstatus.Test(VehState::Stopped) ? moving : standing).push_back(v->index);
	}
	_switch_ms = static_cast<int32_t>(METRO_CINEMA_SWITCH_MIN_MS + InteractiveRandomRange(METRO_CINEMA_SWITCH_MAX_MS - METRO_CINEMA_SWITCH_MIN_MS + 1));
	const std::vector<VehicleID> &list = moving.empty() ? standing : moving;
	if (list.empty()) return GetTarget() != nullptr; // The only one: stay with it.
	_cinema_vehicle = list[InteractiveRandomRange(static_cast<uint32_t>(list.size()))];
	SetWindowDirty(WindowClass::MetroCinema, 0);
	return true;
}

/** Text of the current target for the panel. */
static std::string TargetText()
{
	return GetTarget() != nullptr ? GetString(STR_METRO_CINEMA_TARGET_VEHICLE, _cinema_vehicle) : GetString(STR_METRO_CINEMA_TARGET_NONE);
}

/* ---------------------------------------------------------------------------------------------- */
/* Camera                                                                                         */
/* ---------------------------------------------------------------------------------------------- */

/** Aim the viewport of a window at the world point. */
static void AimViewport(Window *w, double x, double y, double z)
{
	if (w == nullptr || w->viewport == nullptr) return;
	w->viewport->follow_vehicle = VehicleID::Invalid();
	Point pt = RemapCoords(static_cast<int>(x), static_cast<int>(y), static_cast<int>(z));
	w->viewport->dest_scrollpos_x = pt.x - w->viewport->virtual_width / 2;
	w->viewport->dest_scrollpos_y = pt.y - w->viewport->virtual_height / 2;
}

/** Underground trains are seen only in the underground view: switch it on for them and back after. */
static void UpdateUndergroundView()
{
	const Vehicle *v = GetTarget();
	bool want = v != nullptr && MetroIsVehicleUnderground(v->GetMovingFront());
	if (want && !_metro_underground_view) {
		MetroToggleUndergroundView();
		_cinema_turned_underground = true;
	} else if (!want && _cinema_turned_underground) {
		if (_metro_underground_view) MetroToggleUndergroundView();
		_cinema_turned_underground = false;
	}
}

/** One frame of the camera. */
static void UpdateCamera(uint delta_ms)
{
	if (_cinema_mode == CinemaMode::Auto) _switch_ms -= static_cast<int32_t>(delta_ms);
	/* The time is up or the vehicle is gone (sold, crashed): go to another one. */
	if ((_cinema_mode == CinemaMode::Auto && _switch_ms <= 0) || GetTarget() == nullptr) PickRandomTarget();
	const Vehicle *v = GetTarget();
	if (v == nullptr) return;
	UpdateUndergroundView();

	const Vehicle *front = v->GetMovingFront();
	const int8_t *dir = _metro_cinema_dir_vec[to_underlying(v->type == VehicleType::Train ? Train::From(front)->GetMovingDirection() : front->direction) & 7];
	double len = std::hypot(dir[0], dir[1]);
	double aim_x = front->x_pos - dir[0] / len * METRO_CINEMA_BEHIND_PX;
	double aim_y = front->y_pos - dir[1] / len * METRO_CINEMA_BEHIND_PX;
	double z = front->z_pos;

	double dist = std::hypot(aim_x - _cam_x, aim_y - _cam_y);
	if (!_cam_valid || dist > METRO_CINEMA_JUMP_PX) {
		_cam_x = aim_x;
		_cam_y = aim_y;
		_cam_z = z;
		_cam_valid = true;
	} else {
		double a = 1.0 - std::exp(-static_cast<double>(delta_ms) / METRO_CINEMA_SMOOTH_MS);
		_cam_x += (aim_x - _cam_x) * a;
		_cam_y += (aim_y - _cam_y) * a;
		_cam_z += (z - _cam_z) * a;
	}

	AimViewport(GetMainWindow(), _cam_x, _cam_y, _cam_z);
	AimViewport(FindWindowById(WindowClass::MetroCinemaView, 0), _cam_x, _cam_y, _cam_z);
}

/* ---------------------------------------------------------------------------------------------- */
/* Windows                                                                                        */
/* ---------------------------------------------------------------------------------------------- */

/** Widgets of the cinema panel. */
enum MetroCinemaWidgets : WidgetID {
	WID_MCN_FOLLOW, ///< Mode "follow".
	WID_MCN_AUTO,   ///< Mode "auto".
	WID_MCN_TARGET, ///< What the camera follows.
	WID_MCN_NEXT,   ///< Another random vehicle.
	WID_MCN_HIDE,   ///< Hide the interface.
	WID_MCN_EXIT,   ///< End the cinema.
};

/** Widgets of the full screen view. */
enum MetroCinemaViewWidgets : WidgetID {
	WID_MCNV_VIEWPORT, ///< The view.
};

static void SetCinemaHidden(bool hidden);

/** Keys of the cinema in both windows. */
static EventState HandleCinemaKey(uint16_t keycode)
{
	switch (keycode) {
		case WKC_ESC: MetroCinemaStop(); return EventState::Handled;
		case 'H': SetCinemaHidden(!_cinema_hidden); return EventState::Handled;
		case '1': _cinema_mode = CinemaMode::Follow; break;
		case '2': _cinema_mode = CinemaMode::Auto; _switch_ms = 0; break;
		default: return EventState::NotHandled;
	}
	SetWindowDirty(WindowClass::MetroCinema, 0);
	return EventState::Handled;
}

static constexpr std::initializer_list<NWidgetPart> _nested_metro_cinema_widgets = {
	NWidget(NWID_HORIZONTAL),
		NWidget(WWT_CLOSEBOX, Colours::Grey),
		NWidget(WWT_CAPTION, Colours::Grey), SetStringTip(STR_METRO_CINEMA_CAPTION, STR_TOOLTIP_WINDOW_TITLE_DRAG_THIS),
		NWidget(WWT_STICKYBOX, Colours::Grey),
	EndContainer(),
	NWidget(WWT_PANEL, Colours::Grey),
		NWidget(NWID_HORIZONTAL, NWidContainerFlag::EqualSize),
			NWidget(WWT_TEXTBTN, Colours::Grey, WID_MCN_FOLLOW), SetFill(1, 0), SetStringTip(STR_METRO_CINEMA_FOLLOW, STR_METRO_CINEMA_FOLLOW_TOOLTIP),
			NWidget(WWT_TEXTBTN, Colours::Grey, WID_MCN_AUTO), SetFill(1, 0), SetStringTip(STR_METRO_CINEMA_AUTO, STR_METRO_CINEMA_AUTO_TOOLTIP),
		EndContainer(),
		NWidget(WWT_TEXT, Colours::Invalid, WID_MCN_TARGET), SetMinimalSize(300, 12), SetFill(1, 0), SetPadding(2, 4, 2, 4),
		NWidget(NWID_HORIZONTAL, NWidContainerFlag::EqualSize),
			NWidget(WWT_PUSHTXTBTN, Colours::Grey, WID_MCN_NEXT), SetFill(1, 0), SetStringTip(STR_METRO_CINEMA_NEXT, STR_METRO_CINEMA_NEXT_TOOLTIP),
			NWidget(WWT_PUSHTXTBTN, Colours::Grey, WID_MCN_HIDE), SetFill(1, 0), SetStringTip(STR_METRO_CINEMA_HIDE, STR_METRO_CINEMA_HIDE_TOOLTIP),
			NWidget(WWT_PUSHTXTBTN, Colours::Grey, WID_MCN_EXIT), SetFill(1, 0), SetStringTip(STR_METRO_CINEMA_EXIT, STR_METRO_CINEMA_EXIT_TOOLTIP),
		EndContainer(),
	EndContainer(),
};

/** The panel of the cinema: modes, target, hide and exit. It runs the camera every frame. */
struct MetroCinemaWindow : Window {
	MetroCinemaWindow(WindowDesc &desc, WindowNumber number) : Window(desc)
	{
		this->InitNested(number);
	}

	void Close(int data = 0) override
	{
		if (_cinema_active) MetroCinemaStop();
		this->Window::Close(data);
	}

	void OnPaint() override
	{
		this->SetWidgetLoweredState(WID_MCN_FOLLOW, _cinema_mode == CinemaMode::Follow);
		this->SetWidgetLoweredState(WID_MCN_AUTO, _cinema_mode == CinemaMode::Auto);
		this->DrawWidgets();
	}

	std::string GetWidgetString(WidgetID widget, StringID stringid) const override
	{
		if (widget == WID_MCN_TARGET) return TargetText();
		return this->Window::GetWidgetString(widget, stringid);
	}

	void OnClick([[maybe_unused]] Point pt, WidgetID widget, [[maybe_unused]] int click_count) override
	{
		switch (widget) {
			case WID_MCN_FOLLOW: HandleCinemaKey('1'); break;
			case WID_MCN_AUTO: HandleCinemaKey('2'); break;
			case WID_MCN_NEXT: PickRandomTarget(); this->SetDirty(); break;
			case WID_MCN_HIDE: SetCinemaHidden(true); break;
			case WID_MCN_EXIT: MetroCinemaStop(); break;
		}
	}

	EventState OnKeyPress([[maybe_unused]] char32_t key, uint16_t keycode) override
	{
		return HandleCinemaKey(keycode);
	}

	void OnRealtimeTick(uint delta_ms) override
	{
		if (!_cinema_active) return;
		VehicleID vehicle = _cinema_vehicle;
		UpdateCamera(std::min<uint>(delta_ms, 200));
		if (_hint_ms > 0) {
			_hint_ms = _hint_ms > delta_ms ? _hint_ms - delta_ms : 0;
			if (_hint_ms == 0) SetWindowDirty(WindowClass::MetroCinemaView, 0);
		}
		if (vehicle != _cinema_vehicle) this->SetWidgetDirty(WID_MCN_TARGET);
	}
};

static WindowDesc _metro_cinema_desc(__FILE__, __LINE__,
	WindowPosition::Automatic, "metro_cinema", 0, 0,
	WindowClass::MetroCinema, WindowClass::None,
	{},
	_nested_metro_cinema_widgets
);

static constexpr std::initializer_list<NWidgetPart> _nested_metro_cinema_view_widgets = {
	NWidget(NWID_VIEWPORT, Colours::Invalid, WID_MCNV_VIEWPORT), SetMinimalSize(64, 64),
};

/** Full screen view over all windows while the interface is hidden. */
struct MetroCinemaViewWindow : Window {
	MetroCinemaViewWindow(WindowDesc &desc, WindowNumber number) : Window(desc)
	{
		this->InitNested(number);
		const Window *main = GetMainWindow();
		NWidgetViewport *nvp = this->GetWidget<NWidgetViewport>(WID_MCNV_VIEWPORT);
		nvp->InitializeViewport(this, TileXY(Map::MaxX() / 2, Map::MaxY() / 2).base(), main->viewport->zoom);
		this->viewport->scrollpos_x = main->viewport->scrollpos_x + (main->viewport->virtual_width - this->viewport->virtual_width) / 2;
		this->viewport->scrollpos_y = main->viewport->scrollpos_y + (main->viewport->virtual_height - this->viewport->virtual_height) / 2;
		this->viewport->dest_scrollpos_x = this->viewport->scrollpos_x;
		this->viewport->dest_scrollpos_y = this->viewport->scrollpos_y;
		this->viewport->map_type = main->viewport->map_type;
	}

	Point OnInitialPosition([[maybe_unused]] int16_t sm_width, [[maybe_unused]] int16_t sm_height, [[maybe_unused]] int window_number) override
	{
		return {0, 0};
	}

	void UpdateWidgetSize(WidgetID widget, Dimension &size, [[maybe_unused]] const Dimension &padding, [[maybe_unused]] Dimension &fill, [[maybe_unused]] Dimension &resize) override
	{
		if (widget == WID_MCNV_VIEWPORT) size = {static_cast<uint>(_screen.width), static_cast<uint>(_screen.height)};
	}

	void OnPaint() override
	{
		this->DrawWidgets();
		if (_hint_ms > 0) {
			int pad = ScaleGUITrad(8);
			DrawString(pad, _screen.width - pad, pad, STR_METRO_CINEMA_HINT, TextColour::White, AlignmentH::Start, false, FontSize::Normal);
			DrawString(pad, _screen.width - pad, pad + GetCharacterHeight(FontSize::Normal) + 2, TargetText(), TextColour::Yellow, AlignmentH::Start, false, FontSize::Normal);
		}
	}

	EventState OnKeyPress([[maybe_unused]] char32_t key, uint16_t keycode) override
	{
		return HandleCinemaKey(keycode);
	}

	void OnMouseWheel(int wheel, [[maybe_unused]] WidgetID widget) override
	{
		ZoomInOrOutToCursorWindow(wheel < 0, this);
	}
};

static WindowDesc _metro_cinema_view_desc(__FILE__, __LINE__,
	WindowPosition::Manual, nullptr, 0, 0,
	WindowClass::MetroCinemaView, WindowClass::None,
	{WindowDefaultFlag::NoFocus},
	_nested_metro_cinema_view_widgets
);

static void ShowCinemaView()
{
	CloseWindowById(WindowClass::MetroCinemaView, 0);
	new MetroCinemaViewWindow(_metro_cinema_view_desc, 0);
}

static void SetCinemaHidden(bool hidden)
{
	_cinema_hidden = hidden;
	if (hidden) {
		_hint_ms = METRO_CINEMA_HINT_MS;
		ShowCinemaView();
	} else {
		CloseWindowById(WindowClass::MetroCinemaView, 0);
	}
}

/* ---------------------------------------------------------------------------------------------- */
/* Start and stop                                                                                 */
/* ---------------------------------------------------------------------------------------------- */

/** Start the cinema camera on a vehicle, or with random vehicles of the player for an invalid one. */
void MetroCinemaStart(VehicleID vehicle)
{
	_cinema_active = true;
	_cam_valid = false;
	_cinema_hidden = false;
	if (Vehicle::IsValidID(vehicle)) {
		_cinema_mode = CinemaMode::Follow;
		_cinema_vehicle = Vehicle::Get(vehicle)->First()->index;
	} else {
		_cinema_mode = CinemaMode::Auto;
		_cinema_vehicle = VehicleID::Invalid();
		_switch_ms = 0;
	}
	Window *w = FindWindowById(WindowClass::MetroCinema, 0);
	if (w == nullptr) {
		new MetroCinemaWindow(_metro_cinema_desc, 0);
	} else {
		w->SetDirty();
	}
}

void MetroCinemaStop()
{
	if (!_cinema_active) return;
	_cinema_active = false;
	if (_cinema_turned_underground && _metro_underground_view) MetroToggleUndergroundView();
	_cinema_turned_underground = false;
	_cinema_vehicle = VehicleID::Invalid();
	CloseWindowById(WindowClass::MetroCinemaView, 0);
	CloseWindowById(WindowClass::MetroCinema, 0);
}

/** Console "metro_cinema [start [vehicle] | stop | mode <0-1> | next | hide | status]". */
bool ConMetroCinema(std::span<std::string_view> argv)
{
	if (argv.size() < 2) {
		IConsolePrint(CC_HELP, "Metro mod cinema camera. Usage: metro_cinema start [vehicle] | stop | mode <0 follow, 1 auto> | next | hide | status");
		return true;
	}
	std::string_view cmd = argv[1];
	if (cmd == "start") {
		VehicleID v = argv.size() > 2 ? VehicleID(ParseInteger<uint>(argv[2]).value_or(VehicleID::Invalid().base())) : VehicleID::Invalid();
		MetroCinemaStart(v);
	} else if (cmd == "stop") {
		MetroCinemaStop();
	} else if (cmd == "mode" && argv.size() > 2) {
		HandleCinemaKey(static_cast<uint16_t>('1' + std::min<uint>(ParseInteger<uint>(argv[2]).value_or(1), 1)));
	} else if (cmd == "next") {
		PickRandomTarget();
	} else if (cmd == "hide") {
		if (_cinema_active) SetCinemaHidden(!_cinema_hidden);
	} else if (cmd == "frame") {
		/* Advance the camera without a screen (tests): frame <ms>. */
		if (_cinema_active) UpdateCamera(argv.size() > 2 ? ParseInteger<uint>(argv[2]).value_or(30) : 30);
	}
	IConsolePrint(CC_INFO, "cinema: active {}, mode {}, vehicle {} '{}', camera ({:.0f}, {:.0f}, {:.0f}), next switch in {} ms, hidden {}, underground view by camera {}",
			_cinema_active, to_underlying(_cinema_mode), _cinema_vehicle, TargetText(), _cam_x / TILE_SIZE, _cam_y / TILE_SIZE, _cam_z, _switch_ms, _cinema_hidden, _cinema_turned_underground);
	return true;
}
