#pragma once

// THE MAIN MENU'S SCREEN STAYS PUT (menuscreen, Stable).
//
// UEVR draws the game's whole 2D layer on one quad and the profile ships it following the head
// (UI_FollowView=true), which the HUD needs. At the main menu that makes the menu swing with every turn
// of the head. While the main menu is up this sets UI_FollowView to false, so the quad rides UEVR's room
// base instead, and points that base where the player is looking, once. The loading screen after the menu
// keeps the same quad. When gameplay begins, the player's own values go back.
//
// FEATURE menuscreen. Hook slots: parse_key, game_tick_late. Table: kMenuScreenHooks.

#include "features/FeatureHooks.hpp"

namespace halo {

extern const FeatureHooks kMenuScreenHooks;

bool menuscreen_parse_key(const char* key, const char* val, double v);

// Where the crash marker lives: beside `user_cfg_path`. Called once, when the profile paths are known.
void menuscreen_init(const char* user_cfg_path);

// True while the screen stands on UEVR's room base: nothing else may move that base (game thread).
bool menuscreen_holding();

} // namespace halo
