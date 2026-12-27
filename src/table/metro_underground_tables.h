/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file metro_underground_tables.h Data tables of the metro mod underground layers. */

#ifndef METRO_UNDERGROUND_TABLES_H
#define METRO_UNDERGROUND_TABLES_H

#include "strings.h"

static constexpr uint METRO_LAYER_COUNT = 3; ///< Layers -1, -2, -3.

/** A layer of the metro. */
struct MetroLayerSpec {
	StringID name;
	uint16_t cost_percent; ///< Track piece price in percent of a plain rail piece.
};

static const MetroLayerSpec _metro_layer_specs[METRO_LAYER_COUNT] = {
	{ STR_METRO_LAYER_1, 300 },
	{ STR_METRO_LAYER_2, 500 },
	{ STR_METRO_LAYER_3, 800 },
};

/* Opening of the layers (DESIGN.md "Слои"). */
static constexpr int32_t METRO_LAYER_1_YEAR = 1960;            ///< Layer -1 opens.
static constexpr int32_t METRO_LAYER_2_MIN_GAP = 5;            ///< Layer -2 opens at least this many years after -1.
/* Fallback years of the rail types when no engine of the type exists (NewGRF sets without them). */
static constexpr int32_t METRO_FALLBACK_ELECTRIC_YEAR = 1960;
static constexpr int32_t METRO_FALLBACK_MONORAIL_YEAR = 2000;
static constexpr int32_t METRO_FALLBACK_MAGLEV_YEAR = 2025;

/* What may lie above layer -1: roads, small houses (country houses) and open land. */
static constexpr uint32_t METRO_SMALL_HOUSE_POPULATION = 30;   ///< A small house: 1x1 with at most this many residents (as in DESIGN.md "Службы").

/* Inclines between layers (DESIGN.md "Переходы и пересечения"). */
static constexpr uint METRO_INCLINE_MIN_LENGTH = 2;          ///< Shortest incline, tiles.
static constexpr uint METRO_INCLINE_MAX_LENGTH = 3;          ///< Longest incline, tiles.
static constexpr uint16_t METRO_INCLINE_COST_PERCENT = 150;  ///< An incline piece costs this percent of a piece of the deeper layer.
static constexpr uint16_t METRO_INCLINE_SPEED_KMH = 60;      ///< Trains slow down to this on inclines (applied with the trains, step 5).

/* Transformer (step 5). */
static constexpr uint METRO_TRANSFORMER_COST_FACTOR = 25; ///< Price in pieces of layer -1: expensive (DESIGN.md "Трансформер").

/* Stations (step 4). */
static constexpr uint METRO_ENTRANCE_PLATFORM_RADIUS = 3; ///< An entrance joins platforms within this many tiles (DESIGN.md "Вход").

/* Underground view. */
static constexpr uint METRO_UNDERGROUND_DECOR_RARITY = 28;  ///< One tile in this many has a decoration in the earth (placeholder rocks for now).

/** A rock or mineral of the underground. */
struct MetroRockSpec {
	StringID name;
	uint16_t cost_percent; ///< Digging costs this percent of the price in ordinary earth.
	uint8_t layers;        ///< Bit per layer where it occurs.
	uint8_t weight;        ///< How often, against the others of the layer.
};

/** In the order of #MetroRock. */
static const MetroRockSpec _metro_rock_specs[] = {
	{ STR_METRO_ROCK_SAND,     150, 0b001, 3 },
	{ STR_METRO_ROCK_COAL,     150, 0b011, 3 },
	{ STR_METRO_ROCK_WATER,    200, 0b111, 2 },
	{ STR_METRO_ROCK_IRON,     200, 0b010, 3 },
	{ STR_METRO_ROCK_COPPER,   200, 0b010, 2 },
	{ STR_METRO_ROCK_GRANITE,  250, 0b110, 3 },
	{ STR_METRO_ROCK_GOLD,     300, 0b100, 2 },
	{ STR_METRO_ROCK_DIAMONDS, 400, 0b100, 1 },
	{ STR_METRO_ROCK_MAGMA,    500, 0b100, 2 },
};

static constexpr uint METRO_ROCK_CELL = 16;         ///< At most one deposit in a square of this many tiles.
static constexpr uint METRO_ROCK_CHANCE = 60;       ///< Percent of the squares with a deposit.
static constexpr uint METRO_ROCK_MIN_RADIUS = 2;    ///< Smallest deposit, tiles.
static constexpr uint METRO_ROCK_MAX_RADIUS = 5;    ///< Largest deposit, tiles.
static constexpr uint METRO_TUNNEL_LAMP_STEP = 3;   ///< A lamp in every so many tiles of a tunnel.

/* Entrance: a one-tile pavilion on the surface. */
static constexpr uint METRO_ENTRANCE_COST_FACTOR = 20;         ///< Price in plain rail pieces.

#endif /* METRO_UNDERGROUND_TABLES_H */
