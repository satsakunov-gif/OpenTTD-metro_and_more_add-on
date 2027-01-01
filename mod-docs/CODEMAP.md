# Карта кода

Короткая карта форка (JGR's Patchpack) — где что лежит. Все пути от корня репозитория.

## Тайлы карты
- `src/map_type.h`, `src/map_func.h`, `src/map.cpp` — хранилище карты (`Tile`, `TileExtended`, поля m1..m8), размеры и обход тайлов.
- `src/tile_type.h`, `src/tile_map.h` — типы тайлов (`TileType`), высота, владелец.
- `src/tile_cmd.h`, `src/landscape.cpp` — таблица обработчиков типа тайла (`_tile_type_procs`: отрисовка, снос, тики) и общий цикл ландшафта.
- `docs/landscape.html`, `docs/landscape_grid.html` — раскладка битов m1..m8 для каждого типа тайла.
- `src/rail_map.h`, `src/rail_cmd.cpp` — тайлы путей: биты карты и команды постройки.
- `src/tunnel_map.h`, `src/tunnelbridge_map.h`, `src/tunnelbridge_cmd.cpp` — тоннели и мосты (основа для метро).
- `src/road_map.h`, `src/road_cmd.cpp` — дороги и трамвайные пути.
- `src/station_map.h`, `src/station_cmd.cpp` — тайлы и постройка станций, зона охвата.
- `src/object_map.h`, `src/object_cmd.cpp` — объекты (маяки, ЛЭП ванили, своё — вентшахты, подстанции).
- `src/clear_cmd.cpp`, `src/tree_cmd.cpp`, `src/water_cmd.cpp`, `src/industry_cmd.cpp` — пустая земля, деревья, вода, индустрии.
- `src/viewport.cpp` — отрисовка карты в окне (слой «подземка» придётся встраивать сюда).
- `src/smallmap_gui.cpp` — мини-карта (режимы карты, тепловые карты).

## Транспорт
- `src/vehicle_base.h`, `src/vehicle.cpp` — базовый класс транспорта, общий тик.
- `src/train.h`, `src/train_cmd.cpp` — поезда (движение, ускорение, питание).
- `src/roadveh.h`, `src/roadveh_cmd.cpp` — автобусы, грузовики, трамваи.
- `src/ship_cmd.cpp`, `src/aircraft_cmd.cpp` — корабли и самолёты.
- `src/effectvehicle.cpp`, `src/effectvehicle_base.h` — визуальные эффекты (образец для пешеходов).
- `src/disaster_vehicle.cpp` — спецтранспорт-катастрофы.
- `src/engine.cpp`, `src/table/engines.h` — модели транспорта и их таблица.
- `src/rail.h`, `src/table/railtypes.h` — типы путей (обычные, электро, монорельс, маглев).
- `src/elrail.cpp` — электрификация путей и провода.
- `src/depot_cmd.cpp`, `src/depot_gui.cpp` — депо.
- `src/order_cmd.cpp`, `src/timetable_cmd.cpp` — приказы и расписания.
- `src/pathfinder/yapf/` — поиск пути (YAPF).
- `src/linkgraph/` — граф связей и распределение пассажиров/грузов.
- `src/economy.cpp` — погрузка/выгрузка, доходы, ежемесячная экономика.
- `src/station.cpp`, `src/station_base.h` — станции, рейтинг станций.

## Города
- `src/town.h` — структура `Town` (население, рост, `ratings` компаний).
- `src/town_cmd.cpp` — тик города (`OnTick_Town`), рост, постройка домов, годовой цикл (`TownsYearlyLoop`).
- `src/house.h`, `src/table/town_land.h` — описания домов и их спрайты.
- `src/newgrf_house.cpp`, `src/newgrf_town.cpp` — NewGRF-дома и переменные города.
- `src/town_map.h` — биты тайла дома.
- `src/subsidy.cpp`, `src/goal.cpp`, `src/story.cpp` — субсидии, цели и сюжетные страницы (пригодится для нужд/контрактов).

## Рейтинг администрации
- `src/town_cmd.cpp` — `UpdateTownRating` (ежемесячный расчёт), `ChangeTownRating` (изменение при сносе/вырубке), `CheckIfAuthorityAllowsNewStation`, действия администрации (реклама, подкуп, финансирование).
- `src/town_gui.cpp` — `TownAuthorityWindow` (окно администрации), `TownViewWindow` (окно города), `TownDirectoryWindow` (список).
- `src/table/settings/difficulty_settings.ini` — настройки отношения городов (`town_council_tolerance`).

## Окна интерфейса
- `src/window.cpp`, `src/window_gui.h` — базовый класс `Window`, `WindowDesc`.
- `src/widget.cpp`, `src/widget_type.h`, `src/widgets/*_widget.h` — виджеты и номера виджетов окон.
- `src/toolbar_gui.cpp`, `src/main_gui.cpp` — главная панель и горячие клавиши.
- `src/news_gui.cpp` — новости (`AddNewsItem`).
- `src/company_gui.cpp` — финансы компании (годовая сводка — `ShowCompanyFinances` из `CompaniesYearlyLoop` в `src/company_cmd.cpp`).
- `src/settings_gui.cpp` — окно настроек.
- `src/lang/english.txt`, `src/lang/russian.txt` — строки интерфейса (новые строки сюда).

## Сохранения
- `src/sl/` — система сохранений JGR (используется для своих сейвов).
- `src/sl/saveload.cpp`, `src/sl/saveload.h` — ядро, `SaveLoad`-описания полей, чанки.
- `src/sl/extended_ver_sl.h`, `src/sl/extended_ver_sl.cpp` — расширенные версии фич (`XSLFI_*`) — сюда добавлять версии фич мода.
- `src/sl/afterload.cpp` — пост-обработка после загрузки, миграции старых сейвов.
- `src/sl/town_sl.cpp`, `src/sl/map_sl.cpp`, `src/sl/station_sl.cpp`, `src/sl/vehicle_sl.cpp` — сохранение городов, карты, станций, транспорта.
- `src/saveload/` — загрузчик сейвов ванильного OpenTTD (`namespace upstream_sl`), не трогать.

## Прочее, нужное на следующих этапах
- `src/date.cpp` — дневной/месячный/годовой циклы (`CompaniesYearlyLoop`, `TownsYearlyLoop`).
- `src/timer/` — таймеры игровых тиков и календаря.
- `src/network/core/http.h`, `src/network/core/http_winhttp.cpp` — HTTP-запросы в фоне (WinHTTP на Windows; для Gemma).
- `src/settings.cpp`, `src/table/settings/*.ini` — настройки; `secrets.cfg` читается в `settings.cpp` (`_secrets_file`), секции в `network_secrets_settings.ini`.
- `src/infrastructure.cpp` — содержание инфраструктуры (ЛЭП).
- `src/newgrf/`, `src/newgrf.cpp` — загрузка NewGRF (образец табличных данных).
- `src/CMakeLists.txt` — список исходников; новые файлы `metro_*` добавлять сюда (`add_files`).

## Код мода
- `src/metro_ai.h`, `src/metro_ai.cpp` — ИИ-рейтинг администрации и годовой отчёт: конфиг из secrets.cfg, очередь запросов, промпты, разбор ответа, хуки изменений в городах, консольная команда `metro_ai`.
- `src/metro_ai_gui.cpp` — окно «Итоги года».
- `src/sl/metro_ai_sl.cpp` — сейв (чанки MTAI, MTYR).
- `src/table/metro_ai_tables.h` — характеры мэров, веса изменений города.
- `src/metro_city.h`, `src/metro_city.cpp` — активные города (активация по первой перевозке — `MetroCityOnCargoMoved`, хуки в `src/economy.cpp`), службы (команда постройки, пассажиры, рост, больница), туристы, достопримечательности, матчи и анимация стадиона (`MetroCityAdjustHousePalette`, хук в `DrawTile_Town`), хук отрисовки `MetroCityDrawTile`, консоль `metro_city`.
- `src/metro_city_gui.cpp` — окно «Службы» города и окно службы по клику.
- `src/metro_city_cmd.h` — команда `MetroBuildService`.
- `src/sl/metro_city_sl.cpp` — сейв (чанк MTCT; чанки пожаров MTFP, MTFR, MTFT старых сейвов пропускаются).
- `src/table/metro_city_tables.h` — службы, туристы, достопримечательности, уровни матчей, мигание прожекторов стадиона.
- Объекты служб — типы 5–7 в `src/object_type.h` и `src/table/object_land.h`, тип 8 — достопримечательности (музей, телебашня, парк — вид 0–2); сдвиг NewGRF-объектов старых сейвов — `src/sl/object_sl.cpp`, `src/sl/afterload.cpp`.
- `src/metro_power.h`, `src/metro_power.cpp` — электросеть (этап 4): ЛЭП (`_metro_power_lines`, тайл → владелец), состояния станций (`_metro_power_plants`: топливо, выработка), поиск сетей заливкой по касанию (`RebuildNetworks`), раз в 32 тика — мощность, потребление, блэкаут по приоритету и мощность электровозов (`UpdatePower`), ежедневно — топливо и аварийные дизели, ежемесячно — содержание; команды `MetroBuildPowerLine`, `MetroBuildPowerObject`, `MetroSetPowerPriority`; отрисовка ЛЭП `MetroPowerDrawTile` (хук в `ViewportAddLandscape`); консоль `metro_power`.
- `src/metro_power_gui.cpp` — окно «Электросеть» (кнопка «Сеть» на панели путей, `src/rail_gui.cpp`) и окно постройки сети с данными сети (клик по объекту).
- `src/metro_power_cmd.h` — команды сети. `src/sl/metro_power_sl.cpp` — сейв (MTPL, MTPP, MTPC). `src/table/metro_power_tables.h` — постройки, мощности, топливо, цены, радиусы.
- Хуки электричества: тяга электровоза — `MetroPowerGetTrainPowerPercent` в `GroundVehicle::GetAcceleration` (`src/ground_vehicle.cpp`) и `Train::UpdateSpeed` (`src/train_cmd.cpp`); уголь ванильной станции — `TriggerIndustryProduction`, нефть газовой станции — `DeliverGoods` (`src/economy.cpp`); строки в окне индустрии — `src/industry_gui.cpp`; дома не строятся под ЛЭП — `CanBuildHouseHere` (`src/town_cmd.cpp`); объекты сети — типы 9–14 (`src/object_type.h`, `src/table/object_land.h`, сдвиг NewGRF-объектов старых сейвов — `src/sl/object_sl.cpp`, `src/sl/afterload.cpp`); настройка `vehicle.metro_trains_need_grid`.
- `src/metro_town.h`, `src/metro_town.cpp` — жизнь города (этап 5): районы (`_metro_districts`, `GetMetroDistrictTypeAt`), вероятность деловых домов (`MetroTownAdjustHouseProbability`, хук в `TryBuildTownHouse`), поездки на работу (ежедневно), миграция и привлекательность (раз в 5 месяцев), влияние на рост (`MetroTownAdjustGrowthRate`, из `MetroCityAdjustGrowthRate`), строки окна города; консоль `metro_town`. Поездки идут по городам частями каждый тик (`UpdateCommutingSlice`). `src/metro_town_gui.cpp` — окно «Районы». `src/sl/metro_town_sl.cpp` — сейв (MTDS, MTTL). `src/table/metro_town_tables.h` — числа.
- `src/metro_traffic.h`, `src/metro_traffic.cpp` — машинки, пробки и пешеходы (этап 6), всё визуальное и не в сейве: города в видимых окнах (`UpdateTownsInView`, раз в 32 тика), машинки (`_cars`, движение по пикселю без поиска пути — `MoveCar`/`ChooseDirection`), пешеходы (`_pedestrians`), оценка пробок по городу (`UpdateJamEstimates`, каждый город раз в 256 тиков), замедление автобусов игрока `MetroTrafficAdjustRoadVehicleSpeed` (хук в `RoadVehicle::GetCurrentMaxSpeed`), отрисовка `MetroTrafficDrawTile` (хук в `ViewportAddLandscape`), день матча через `MetroCityGetMatchDayStadium`; консоль `metro_traffic status`. `src/table/metro_traffic_tables.h` — числа и спрайты.
- `src/metro_elevated.h`, `src/metro_elevated.cpp`, `src/metro_elevated_cmd.h` — надземный монорельс (этап 7): уровень тайла в битах карты (`GetMetroElevation`, рампа `IsMetroRamp`), высота пути (`MetroElevatedTrackPixelZ`, хуки в `GetSlopePixelZ_Rail`, `GetSlopePixelZ_Station`, `GetSlopePixelZ_TunnelBridge`, `GetBridgeHeight`), проверка стыков по высоте (`MetroCheckTrackEdges`, хуки в `CmdBuildSingleRail`, `CmdBuildRailStation`, `CmdBuildTrainDepot`, `CmdBuildBridge`), отрисовка опор и подъём спрайтов пути как у фундамента (`MetroDrawElevatedBase`, хуки в `DrawTile_Rail`, `DrawTile_Station`, `DrawTile_TunnelBridge`; пролёты над домами — `DrawBridgeMiddle` в `DrawTile_Town`), команды `MetroElevateLine`, `MetroElevateRail`, `MetroBuildElevatedSpan` (обёртка над `CmdBuildBridge` с `_metro_elevated_bridge_level`), инструменты уровня +1 `MetroElevatedTools` (в панели путей, см. `metro_level_tools.h`), консоль `metro_elevated`. `src/table/metro_elevated_tables.h` — числа.
- `src/metro_level_tools.h` — уровень стройки в панели путей (`rail_gui.cpp`): выпадающий список `WID_RAT_METRO_LEVEL` (+1 эстакада, 0 земля, −1..−3 метро; `_metro_build_level`), вместо кнопок путей — кнопки инструментов уровня `MetroLevelTools` (`WID_RAT_METRO_TOOL_FIRST`…, описание подсказкой), кнопка «Описание» раскрывает их список (строки `DrawMetroToolRow`, тем же рисуется список электросети), `ShowRailToolbarAtMetroLevel`. Кнопка ломаной прокладки (polyrail) скрыта (`METRO_SHOW_POLYRAIL`).
- `src/metro_station_names.h`, `src/metro_station_names.cpp` — названия новых станций по объекту или району (этап 7, хук `MetroNameNewStation` в `BuildStationPart`), консоль `metro_station near`. `src/table/metro_station_names_tables.h` — объекты, радиус, строки.
- `src/metro_trams.h`, `src/metro_trams.cpp` — встроенные трамваи (этап 7): движки в области `METRO_TRAM_GRFID` таблицы номеров движков (`MetroSetupTramEngines` в `AfterLoadGRFs`, пропуск в `FinaliseEngineArray`, запуск в старых сейвах `MetroTramsAfterLoad` → `StartupEngineAddedAfterLoad`), консоль `metro_trams list|track`. `src/table/metro_tram_tables.h` — набор. Обособленный трамвайный путь — `ROADTYPE_METRO_TRAM` в `src/road_type.h` и `src/table/roadtypes.h`; без пробок — `MetroTrafficAdjustRoadVehicleSpeed`.
- `src/metro_underground.h`, `src/metro_underground.cpp`, `src/metro_underground_cmd.h` — метро, этап 8 шаг 1: разреженный подземный слой `_metro_underground` (ключ `MetroUndergroundKey(тайл, слой)` → пути и владелец), даты слоёв `GetMetroLayerYear` (по первым локомотивам ELRL/MONO/MGLV), правила поверхности `MetroCheckUndergroundSurface`, команды `MetroBuildUndergroundTrack`, `MetroBuildEntrance` (объект `OBJECT_METRO_ENTRANCE` = 15), вид «поверхность / подземка» `MetroToggleUndergroundView` / `MetroCycleUndergroundLayer` (Ctrl+U, Ctrl+Shift+U в `main_gui.cpp`) и его отрисовка `MetroUndergroundDrawTile` (хук в `ViewportAddLandscape`), наклоны между слоями (`MetroUndergroundTile::incline`, команда `MetroBuildIncline`), инструменты уровней −1..−3 `MetroUndergroundTools` (в панели путей), консоль `metro_underground`. `src/sl/metro_underground_sl.cpp` — сейв (MTUG). `src/table/metro_underground_tables.h` — числа.
- `src/metro_overlay.h`, `src/metro_overlay.cpp` — подземка как полноценные тайлы (этап 8, шаги 4–5): `_metro_overlay` (тайл → `Tile`+`TileExtended`), подстановка в карту `MetroUndergroundScope` (вокруг цикла тиков поездов в `CallVehicleTicks`, `OnPeriodic`/`OnNewDay` подземных поездов, подземных команд), правка тайлов `MetroOverlayAddTrack`/`RemoveTrack`, отрисовка настоящего тайла в виде подземки `MetroOverlayDrawTile`, скрытие подземного транспорта (`MetroIsUndergroundVehicleTile`, `ViewportAddVehiclesIntl`). Сейв — чанк MTUO в `src/sl/metro_underground_sl.cpp`. Защита миров — `MetroCheckSurfaceRail` (хуки в `CmdBuildSingleRail`, `CmdBuildTrainDepot`, `CmdBuildRailStation`).
- `src/metro_trains.h`, `src/metro_trains.cpp` — составы метро (этап 8, шаг 6): движки в области `METRO_TRAIN_GRFID` ("MTRT"; локальный номер 2·i — голова, 2·i+1 — вагон), `MetroSetupTrainEngines` в `AfterLoadGRFs` (типы пути — и в `railtypelabels`, иначе движок отключается), `MetroFinaliseTrainRefits` после `CalculateRefitMasks` (вагон под любой груз), `MetroTrainsAfterLoad`, `MetroDepotRefusesEngine` (подземное депо продаёт только метро: `build_vehicle_gui.cpp`, `train_cmd.cpp`), `MetroFindTrainEngine` (для тестов), консоль `metro_underground engines`. `src/table/metro_train_tables.h` — серии. Типы пути: `RAILTYPE_METRO_1..3`, `RAILTYPE_METRO_X` в `src/rail_type.h` и `src/table/railtypes.h` (скрытые; обычные и электрические рельсы совместимы с MTR1/MTRX ради трансформера); `ValParamRailType` в `src/rail.cpp` пускает их, пока подземка подставлена; `GetMetroLayerRailType`, перевод старых сейвов `MetroUndergroundAfterLoadRailTypes` (metro_underground v4). Мощность и состав подземного поезда считаются с подставленной подземкой (`GroundVehicle::PowerChanged`, `Train::ConsistChanged`).
- `src/metro_stations.h`, `src/metro_stations.cpp` — подземные станции (этап 8, шаги 4 и 7): уровни `_metro_station_levels` (команда `CmdMetroUpgradeStation`), входы на тротуаре и в подвале `_metro_extra_entrances` (`CmdMetroBuildExtraEntrance`), `MetroForEachEntranceNear` (охват и требование входа у платформы), `MetroStationRatingModifier` (хук в `GetTargetRating`, `station_cmd.cpp`), `MetroFindEntranceJoinStation` (объединение касанием входа при постройке платформы), рисование `MetroStationsDrawTile` (хук в `viewport.cpp`), очистка уровня в `Station::~Station`. Сохранение — чанки MTSL, MTEE в `src/sl/metro_underground_sl.cpp`. Вентшахты рядом — `MetroPowerHasWorkingVentNear` в `src/metro_power.cpp`. Числа — `src/table/metro_station_tables.h`. Консоль: `metro_underground levels | upgrade <x> <y>|<станция> | extraentrance <x> <y> [remove] | testextra <станция> | testmoney <сумма>`. Имена подземных станций в стиле метро — `MetroNameNewStation` (`src/metro_station_names.cpp`).
- `src/metro_malls.h`, `src/metro_malls.cpp`, `src/metro_malls_cmd.h` — подземные ТЦ (этап 9): `_metro_malls` (станция → размер, пассажиры за месяц, цена, доход), `CmdMetroBuildMall` (размер 1–3, 0 — закрыть с возвратом 25%), подсчёт пассажиров `MetroMallCountPassengers` (хуки в `UpdateStationWaiting` — `station_cmd.cpp` и `DeliverGoods` — `economy.cpp`), ежемесячный расчёт, окно «Подземные ТЦ» (`WindowClass::MetroMalls`, строка в окне «Метро»). Сохранение — чанк MTML в `src/sl/metro_underground_sl.cpp`. Числа — `src/table/metro_mall_tables.h`. Консоль: `metro_underground malls | mall <станция> <0-3> | mallwindow`.
- `src/metro_heatmap.h`, `src/metro_heatmap.cpp` — тепловая карта (этап 9): оборот станций `_metro_station_traffic` (8 категорий: вид транспорта × пассажиры/грузы, 12 месяцев, пересадки), запись `MetroHeatRecord` (хуки после `Unload`/`Load` в `LoadUnloadVehicle`, `economy.cpp`), сдвиг месяцев, сетка уровней тайлов `MetroHeatPrepare`, легенда и фильтры. Режим `SmallMapType::Heat` и кнопка `WID_SM_HEAT` в `src/smallmap_gui.cpp`/`.h`, `src/widgets/smallmap_widget.h`; цвет линий по объёму — `LinkGraphOverlay::colour_by_volume` (`src/linkgraph/linkgraph_gui.*`). Сохранение — чанк MTHT. Консоль: `metro_underground heat [filter <0-4> <0-2> <0-1>] | heat show`.
- `src/metro_cinema.cpp`, `src/metro_cinema.h`, `src/table/metro_cinema_tables.h` — кинокамера (этап 9), консоль `metro_cinema`.
- `src/metro_contracts.cpp`, `src/metro_contracts_cmd.h`, `src/metro_elections.cpp`, `src/metro_civic.h`, `src/table/metro_civic_tables.h`, `src/sl/metro_civic_sl.cpp` — госконтракты и выборы мэра (этап 9), консоль `metro_civic contracts|elections`.
- `src/metro_letters.cpp`, `src/metro_letters.h`, `src/metro_letters_cmd.h`, `src/sl/metro_letters_sl.cpp` — письма мэрам и память мэров (этап 10, шаг 24), консоль `metro_letters`.
- `src/metro_rings.cpp`, `src/metro_rings.h`, `src/metro_rings_cmd.h` — кольца городов и транспорта (этап 10, шаг 24), консоль `metro_rings`.
- `src/metro_dispatcher.cpp`, `src/metro_dispatcher.h`, `src/metro_dispatcher_cmd.h`, `src/table/metro_dispatcher_tables.h` — диспетчер (этап 9), консоль `metro_dispatch`.
- `mod-sprites/metro_render_sprites.py` — рисует спрайты мода (`--only a,b`, `--sheet файл`), `mod-sprites/metro_pixels.py` — палитра и масштабы.
- Кнопки верхней панели — `WID_TN_METRO_ELEVATED`, `WID_TN_METRO_SUBWAY` в `src/toolbar_gui.cpp`.
- Очередь сигналов обрабатывается до подмены карты — `MetroUndergroundScope` (`src/metro_overlay.cpp`).
- `src/metro_sprites.cpp`, `src/metro_sprites.h`, `src/table/metro_sprite_tables.h` — свои спрайты (этап 10): PNG из `mod-sprites/game` (`MetroSpritesLoad` в `GfxLoadSprites`, чтение в кэше спрайтов — `ReadMetroSprite` в `spritecache.cpp`), `MetroSprite(id, ванильный)`, спрайты транспорта `MetroSpritesVehicleImage`, объектов `MetroSpritesObjectImage`; консоль `metro_sprites`. Конвертер и схема имён — `mod-sprites/`. Ванильные стадион и парк — `MetroSpritesDrawHouse` (хук в `DrawTile_TownHouse`, `town_cmd.cpp`); вагоны метро по грузу — `MetroSpritesVehicleImage(…, cargo)` из `Train::GetImage`; большой павильон узла — `MetroEntranceStationLevel` (`metro_stations.cpp`).
- `src/metro_walkers.cpp`, `src/metro_walkers.h`, `src/table/metro_walker_tables.h` — пешеходы, нарисованные кодом (этап 10): шаблоны пикселей, выбор одежды `MetroWalkerChoose`, рисование в `MetroTrafficDrawTile`.
- Обособленный трамвайный путь рельсами на траве — `MetroDrawDedicatedTramGround` (`src/metro_trams.cpp`), хук в `DrawRoadBits` (`src/road_cmd.cpp`).
