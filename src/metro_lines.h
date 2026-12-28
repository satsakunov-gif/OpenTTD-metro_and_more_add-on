/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file metro_lines.h Metro mod: the lines of the company as a diagram with the load and the interval of the trains. */

#ifndef METRO_LINES_H
#define METRO_LINES_H

#include "order_type.h"

#include <map>

struct Vehicle;

/** What was measured at one stop of an order list (saved in the MTLS chunk; only shown, it changes nothing in the game). */
struct MetroLineStop {
	uint16_t list = 0;      ///< Order list.
	uint16_t order = 0;     ///< Position of the order.
	uint16_t station = 0;
	uint8_t load = 0;       ///< Load of the vehicles leaving, in percent (moving average).
	uint32_t interval = 0;  ///< Ticks between two departures (moving average), 0 = not known yet.
	int64_t last_tick = 0;  ///< Last departure.
};

extern std::map<uint32_t, MetroLineStop> _metro_line_stops; ///< By #MetroLineStopKey.

inline uint32_t MetroLineStopKey(uint16_t list, uint16_t order) { return (static_cast<uint32_t>(list) << 16) | order; }

void MetroLinesReset();
void MetroLinesOnDeparture(const Vehicle *v);
void ShowMetroLinesWindow(OrderListID list = OrderListID::Invalid());

#endif /* METRO_LINES_H */
