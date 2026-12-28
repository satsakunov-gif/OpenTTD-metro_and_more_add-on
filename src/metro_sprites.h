/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file metro_sprites.h Metro mod: own sprites from PNG files with vanilla fallbacks, sprites drawn by code (stage 10). */

#ifndef METRO_SPRITES_H
#define METRO_SPRITES_H

#include "gfx_type.h"
#include "direction_type.h"
#include "engine_type.h"
#include "cargo_type.h"
#include "house_type.h"
#include "tile_type.h"

#include <span>
#include <string_view>

/** The own sprites; see table/metro_sprite_tables.h and mod-sprites/README.md. */
enum class MetroSpriteId : uint16_t {
	Substation, GasPlant, NuclearPlant, SolarPlant, WindTurbine, VentShaft,
	IconGrid, IconLine, IconLineRemove, IconSubstation, IconGasPlant, IconNuclearPlant, IconSolarPlant, IconWindTurbine, IconVentShaft, IconHydroDam,
	Entrance, GroundLayer1, GroundLayer2, GroundLayer3,
	TrainFirst, ///< Head and car of each metro series, in the order of the series table.
	TrainLast = TrainFirst + 15,
	TramFirst, ///< The trams in the order of the tram table.
	TramLast = TramFirst + 3,
	School, Hospital, University,
	CarFirst, ///< Cars and vans by years, in the order of the car sprite table.
	CarLast = CarFirst + 7,
	Pedestrian,
	EntranceBig,      ///< Pavilion of an interchange or megahub station.
	EntranceSidewalk, ///< Sign of an entrance on the sidewalk.
	WagonCoal, WagonCovered, WagonMail, ///< Metro cars carrying coal, other freight, mail.
	Stadium,          ///< Vanilla stadiums (2x2, one picture).
	Park,             ///< Vanilla park.
	Portal,           ///< Portal of a transformer, 4 views (order of #DiagDirection).
	Beam,             ///< Beam of the elevated monorail: 6 pieces in the order of #Track, 4 ramps by #DiagDirection.
	Pillar,           ///< One storey of its pillar, the head and the foot of the pillar.
	Decoration,       ///< Things in the earth of the underground view.
	RockFirst,        ///< Rocks and minerals in the order of #MetroRock, one image per slope each.
	RockLast = RockFirst + 8,
	Tunnel,           ///< Walls of a tunnel along X, along Y, both with a lamp.
	LandmarkMuseum, LandmarkTower, LandmarkPark, ///< Landmarks built by the player.
	IconElevated, IconMetro, ///< Buttons of the main toolbar.
	IconElevRaise, IconElevLower, IconElevSpan, IconElevRamp, ///< Tools of the elevated level.
	IconMetroView, IconMetroLine, IconMetroIncline, IconMetroPlatform, IconMetroDepot, IconMetroTransformer,
	IconMetroEntrance, IconMetroSidewalk, IconMetroUpgrade, IconMetroMall, IconMetroRemove, ///< Tools of the underground levels.
	StationOutline,   ///< Red line along an edge of a station of the surface in the underground view, by #DiagDirection.
	Blocked,          ///< Blue tile where the layer cannot pass.
	IconMetroBlocked, ///< Button for it.
	IconMetroTrackNS, IconMetroTrackX, IconMetroTrackEW, IconMetroTrackY, IconMetroAuto, IconMetroSignals, ///< More buttons of the underground levels.
	Pylon,            ///< Pylon of a power line along X, along Y, both.
	Wire,             ///< Wires over half a tile along X, then along Y, by their rise (-10..10 pixels).
	Platform,         ///< Platforms of the underground stations: axis * 40 + level * 10 + part (#MetroDrawPlatform).
	EntranceEscalators, EntranceMegahub, ///< Pavilions of the stations with escalators and of the megahubs.
	SubstationState,  ///< Substation: under voltage, the same with a spark, without power, not enough power; then the four with a battery.
	HydroDam,         ///< Dam by the direction the water falls (#DiagDirection) * 3 + frame.
	PowerSign,        ///< Sign over a substation: no power, not enough power.
	End,
};

static constexpr uint METRO_WIND_FRAME_TICKS = 6; ///< Ticks per frame of the wind turbine blades.

SpriteID MetroSprite(MetroSpriteId id, SpriteID fallback, uint index = 0);
SpriteID MetroWalkerSprite(uint index);
bool MetroHasSprite(MetroSpriteId id);
void MetroSpritesLoad();
bool MetroSpritesVehicleImage(EngineID engine, Direction direction, SpriteID &sprite, CargoType cargo = INVALID_CARGO);
bool MetroSpritesDrawHouse(const struct TileInfo *ti, HouseID house);
SpriteID MetroSpritesObjectImage(TileIndex tile);
bool ConMetroSprites(std::span<std::string_view> argv);

#endif /* METRO_SPRITES_H */
