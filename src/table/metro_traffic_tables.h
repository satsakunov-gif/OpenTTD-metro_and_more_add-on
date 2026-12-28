/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file metro_traffic_tables.h Data tables of the metro mod town traffic: private cars and pedestrians. */

#ifndef METRO_TRAFFIC_TABLES_H
#define METRO_TRAFFIC_TABLES_H

#include "../core/enum_type.hpp"
#include "../gfx_type.h"
#include "sprites.h"

/* Private cars: visual only, not saved; simulated in detail only around the screen. */
static constexpr uint32_t METRO_CARS_POPULATION_PER_CAR = 60;   ///< One car per this many residents of an active town.
static constexpr uint METRO_CARS_COVERAGE_CUT_PERCENT = 70;     ///< Good transport (all passengers carried) cuts the cars by this much.
static constexpr uint METRO_CARS_MAX_PER_TOWN = 120;            ///< Most cars of a town.
static constexpr uint METRO_CARS_MAX_TOTAL = 600;               ///< Most cars simulated at once (performance).
static constexpr uint METRO_CARS_SPAWN_PER_TICK = 4;            ///< Cars that set out at once at most, see METRO_CARS_SPAWN_TICKS.
static constexpr uint METRO_CARS_ADVANCE_PER_PIXEL = 192;       ///< Speed units (0.5 km/h) accumulated per pixel, as for road vehicles along a road.
static constexpr uint METRO_CARS_FALLBACK_SPEED = 112;          ///< Speed when no bus is available (56 km/h).
static constexpr uint32_t METRO_CARS_ACCELERATION = 90000;     ///< Gain per tick (1/256 speed units) is this by the speed: a car is quicker than a bus.
static constexpr uint32_t METRO_CARS_MAX_ACCELERATION = 1400;   ///< Largest gain per tick.
static constexpr uint METRO_CARS_QUEUE_SPEED = 40;             ///< Speed units left while waiting at the edge of a tile.
static constexpr int METRO_CARS_YIELD_PIXELS = 14;              ///< A car pulls over when a road vehicle of a player is this near behind it ...
static constexpr int METRO_CARS_ASIDE_PIXELS = 3;               ///< ... by so many pixels.
static constexpr int METRO_CARS_LANE_OFFSET = 3;                ///< Distance of the lane from the middle of the road, in pixels.
static constexpr uint METRO_CARS_VIEW_MARGIN_TILES = 8;         ///< Cars are simulated in the viewports plus this margin.

/* Congestion: slows the player's road vehicles on town roads of active towns. */
static constexpr uint METRO_JAM_SLOWDOWN_PER_CAR = 15;          ///< Percent of speed lost per car on the tile.
static constexpr uint METRO_JAM_MAX_SLOWDOWN = 60;             ///< Most percent of speed lost in a jam.
static constexpr uint METRO_JAM_CENTRE_PERCENT = 150;           ///< Estimate (whole town, also off screen): the town centre (inner half of the radius) is this much busier.
static constexpr uint METRO_JAM_OUTSKIRTS_PERCENT = 50;         ///< The same for the outskirts.
static constexpr uint METRO_JAM_ESTIMATE_TICKS = 256;           ///< The estimate of each town is refreshed this often.

/** Vanilla road vehicle sprites used for the private cars (bus and van bodies, by era). */
struct MetroCarSprite {
	int32_t from_year;    ///< First year of the sprite.
	SpriteID sprite;      ///< Sprite for #Direction::N; the other directions follow.
};
static const MetroCarSprite _metro_car_sprites[] = {
	{    0, 0xCD4 }, ///< Old bus.
	{    0, 0xD24 }, ///< Old van.
	{ 1965, 0xCDC }, ///< Bus.
	{ 1965, 0xD94 }, ///< Van.
	{ 1990, 0xCE4 }, ///< Modern bus.
	{ 1990, 0xDCC }, ///< Modern van.
	{ 1980, 0xCDC }, ///< Car of the eighties (own sprite; vanilla bus body as the fallback).
	{ 2010, 0xCE4 }, ///< Modern car (own sprite; vanilla modern bus body as the fallback).
};

/** Colours of the cars (recolour palettes of the companies). */
static constexpr uint METRO_CAR_COLOUR_COUNT = 16;

/* Collisions of the cars: every quarter of a road tile holds one car, see metro_traffic.cpp. */
static constexpr uint METRO_CARS_MIN_TILES = 4;                 ///< Shorter ways are walked.
static constexpr uint METRO_CARS_ROAD_SHARE_PERCENT = 45;       ///< At most this many cars per 100 road tiles of the town.
static constexpr uint METRO_CARS_SPAWN_TICKS = 16;              ///< New cars set out this often.
static constexpr uint METRO_CARS_STUCK_TICKS = 600;             ///< A car that cannot go on for so long parks (disappears).
static constexpr uint METRO_CARS_BRAKE_PER_PIXEL = 14;          ///< Speed units a car may have for each pixel left to the place where it has to stop.
static constexpr int METRO_CARS_TURN_SMOOTHING = 3;             ///< Pixels before and after a corner that are rounded.

/* Places of a town. */
static constexpr uint METRO_PLACES_REFRESH_TICKS = 2048;        ///< The places of a town are looked up this often.
static constexpr uint METRO_PLACES_FIELD_TICKS = 8192;          ///< The distances around a popular place are worked out this often.
static constexpr uint METRO_PLACES_FORGET_TICKS = 16384;        ///< What is not used for so long is forgotten.
static constexpr uint METRO_PLACES_FIELD_MAX_TILES = 4000;      ///< Roads around a popular place at most.
static constexpr uint METRO_PLACES_GOODS_WEIGHT = 12;           ///< Popularity per eighth of accepted goods.
static constexpr uint METRO_PLACES_SIGHT_POPULATION = 5;        ///< Houses with so few people are parks and statues.
static constexpr uint METRO_PLACES_SIGHT_WEIGHT = 40;
static constexpr uint METRO_PLACES_LANDMARK_WEIGHT = 200;
static constexpr uint METRO_PLACES_STADIUM_WEIGHT = 80;
static constexpr uint METRO_PLACES_STATION_WEIGHT = 40;
static constexpr uint METRO_PLACES_STATION_MAX_WEIGHT = 400;

/* People in the metro. */
static constexpr uint METRO_PEOPLE_METRO_PERCENT = 55;          ///< Share of the trips made by metro where there is a line.
static constexpr uint METRO_PEOPLE_ENTRANCE_RADIUS = 14;        ///< People come to an entrance from within this many tiles.
static constexpr uint METRO_PEOPLE_LINES_TICKS = 512;           ///< The lines of the metro are looked up this often.
static constexpr uint METRO_PEOPLE_TRAIN_SCAN_TICKS = 8;        ///< Trains at the platforms are looked for this often.
static constexpr uint METRO_PEOPLE_STROLL_ONE_IN = 40;          ///< Somebody who waits walks up and down in one of so many looks for the train.
static constexpr uint METRO_PEOPLE_MAX_WAIT_STEPS = 3000;       ///< Then a passenger gives up and goes home.
static constexpr uint METRO_PEOPLE_MAX_RIDE_STEPS = 6000;
static constexpr uint METRO_PEOPLE_WAITING_PER_PERSON = 6;      ///< Passengers waiting at a station on screen per person on its platforms.
static constexpr uint METRO_PEOPLE_MIN_AT_STATION = 3;
static constexpr uint METRO_PEOPLE_MAX_PER_PLATFORM_TILE = 4;
static constexpr uint METRO_PEOPLE_MAX_TOTAL = 600;             ///< People on the streets, at the platforms and in the trains.

/* Pedestrians: visual only, not saved, drawn only at a close zoom. */
static constexpr uint32_t METRO_PEDESTRIANS_POPULATION_PER_PERSON = 80; ///< One pedestrian per this many residents.
static constexpr uint METRO_PEDESTRIANS_FLOW_PER_PERSON = 40;           ///< One more per this many passengers of the town's stations last month.
static constexpr uint METRO_PEDESTRIANS_MAX_PER_TOWN = 60;
static constexpr uint METRO_PEDESTRIANS_STEP_TICKS = 4;        ///< Ticks per pixel of walking.
static constexpr int METRO_PEDESTRIANS_SIDEWALK_OFFSET = 6;    ///< Distance of the sidewalk from the middle of the road, in pixels.

/* Stadium on match day (only the day of the match): more cars, jams and a crowd around the stadium. */
static constexpr uint METRO_MATCH_AREA_TILES = 5;               ///< Jams and the crowd within this many tiles of the stadium.
static constexpr uint METRO_MATCH_TO_STADIUM_PERCENT = 50;      ///< Share of the town's cars and pedestrians driving to or from the stadium.

/** Effect of a match on the town traffic, indexed by #MetroMatchLevel. */
struct MetroMatchTrafficSpec {
	uint16_t car_percent;   ///< Cars of the town (and their limit) in percent of a usual day.
	uint8_t jam_percent;    ///< Extra speed lost by the player's road vehicles near the stadium.
	uint8_t crowd;          ///< Extra pedestrians (fans) of the town.
};
static const MetroMatchTrafficSpec _metro_match_traffic[] = {
	{ 150, 20, 20 }, ///< Local.
	{ 200, 30, 40 }, ///< Regional.
	{ 300, 40, 60 }, ///< Final.
};

#endif /* METRO_TRAFFIC_TABLES_H */
