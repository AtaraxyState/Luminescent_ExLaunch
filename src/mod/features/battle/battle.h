#pragma once

#include "exlaunch.hpp"

// Adds support for new ability effects in battle.
void exl_ability_handlers_main();

// Adds support for battle status UI.
void exl_battle_situation_main();

// Adds support for new field effects in battle.
void exl_field_handlers_main();

// Adds support for new move effects in battle.
void exl_move_handlers_main();

// Adds support for new side effects in battle.
void exl_side_handlers_main();

// InFightWeather: in-battle weather visibly changes the battle field (wet, dry, snowy, sandy).
void exl_infight_weather_main();

// Per-frame update of InFightWeather, called from the BattleViewUISystem.OnUpdate hook.
void InFightWeather_OnUpdate(float deltaTime);

// Installs the shared BattleViewUISystem.OnUpdate inline hook (once).
void InstallHooks_BattleViewUISystem_OnUpdate();