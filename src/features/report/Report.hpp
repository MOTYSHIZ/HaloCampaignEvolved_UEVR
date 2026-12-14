#pragma once
#include <string>

// REPORT A PROBLEM (Support page). The player types what went wrong and presses one button; the plugin
// packs that text, the logs, the settings and calibration files and a short description of the PC into
// one zip in <profile>\reports\, and tells the menu where it is. NOTHING IS SENT ANYWHERE: the player
// attaches the file wherever they ask for help.
//
// Commands, from the menu's command file:
//   report:create        build a report from data\halo_vr_report_text.txt (the typed description)
//   report:create:dump   the same, with crash.dmp
//   report:open          show the reports folder on the desktop
//
// The result is written to data\halo_vr_report_status.txt for the menu to read:
//   state=busy | done | failed, then file=, path=, size=, why=
//
// Privacy, which the menu states before the button: every text file has the Windows user folder
// (C:\Users\<name>) replaced by %USERPROFILE%, and the user name, the computer name and Steam or Xbox
// account numbers replaced where they can be found. crash.dmp is a memory snapshot and cannot be cleaned,
// which is why it is a separate tick.
//
// The packing runs on its own thread (it reads several megabytes of log): the game thread only
// collects a few values UEVR must be asked for and starts it.

// True when `line` was a `report:` command (handled, even when one is already running).
// `user_cfg_path` is the profile's halo_vr_user.cfg: the profile folder is taken from it.
bool report_menu_command(const std::string& line, const char* user_cfg_path);
