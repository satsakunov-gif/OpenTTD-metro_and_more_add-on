/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file metro_people.h Metro mod: the people of the towns on screen, on the streets and in the metro (visual, not saved). */

#ifndef METRO_PEOPLE_H
#define METRO_PEOPLE_H

#include "metro_traffic.h"

struct Town;
struct Window;

void MetroPeopleReset();
void MetroPeopleTick();
void MetroPeopleUpdateView();
void MetroPeopleDrawTile(const TileInfo *ti);
void MetroPeopleListActors(std::vector<MetroTrafficActor> &list);
bool MetroPeopleFindActor(uint32_t id, MetroTrafficActor &actor);
uint MetroPeopleWanted(const Town *t);
bool MetroPeopleShowTooltip(Window *w, TileIndex tile);
void MetroPeopleConsoleStatus();
void MetroPeopleConsoleTest();

#endif /* METRO_PEOPLE_H */
