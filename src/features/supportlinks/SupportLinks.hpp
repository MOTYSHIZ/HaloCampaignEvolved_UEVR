#pragma once
#include <string>

// THE MENU'S WEB LINKS (Support page: feedback and support pages). The menu script cannot open a
// browser cleanly itself -- its only route is Lua's os.execute, which starts cmd.exe and can flash
// a console over the game -- so it asks the plugin with a menu command, `open:<name>`.
//
// The plugin opens ONLY the addresses compiled into SupportLinks.cpp, looked up by name. A command
// file is a plain text file anyone can write, so it can never make the plugin open an arbitrary
// address or run anything.
//
// The browser opens on the desktop, and the game would otherwise lose focus to it: the keyboard
// calibration gestures stop (game_window_focused) and the game may ignore the controllers until
// someone clicks back into it -- not something a player in a headset can do. So once the browser
// has taken the foreground the plugin hands it back to the game window; the page waits on the
// desktop for after the session.

// True when `line` was an `open:` command (handled, even if the name is unknown or rate-limited).
bool support_links_menu_command(const std::string& line);

// Show a folder that exists on the desktop, with the same hand-back of the foreground to the game.
// Only for folders the plugin itself owns (the profile's reports folder). False = not a folder, or
// another open is still running.
bool support_open_folder(const std::wstring& dir);
