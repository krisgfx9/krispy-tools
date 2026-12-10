#pragma once
// Game overlay: a few lines of text (battery levels, the playing song, the volume) in the top-left or top-right
// corner of the screen (or anywhere it was dragged to), over a full-screen game. Each Krispy app has its own, off by default, set from the app's
// "Game overlay" submenu; overlays of several apps in one corner stack (BatteryHub, Now Playing, Volume Mixer).
//
// Anti-cheat safe by design (CS2 / VAC, VALORANT and League of Legends / Vanguard): the overlay is an ordinary
// always-on-top window of our own process that Windows' compositor draws over the game. It never opens, reads or
// injects into the game's process, hooks nothing (no DirectX / Present hook, no keyboard or mouse hook), and is
// click-through and never takes focus, so the game never sees it (only in "Move it" mode, started from the menu,
// does it take the mouse so it can be dragged; Windows itself moves it). Deciding when to show reads only windows' class
// names, styles and rectangles, program names from Windows' process list (no handle to any process) and Windows' own
// list of detected games (GameConfigStore). Recognised games (a built-in list, Windows' list, game engines' window
// classes) get it in windowed mode too, in their window's corner; any other app only when borderless full screen.
// The trade-off: like every external overlay it shows over borderless / windowed games; over true exclusive full
// screen Windows may not draw it.
#include <windows.h>

#include <string>
#include <vector>

#include "game_overlay_model.h"

namespace game_overlay {

using overlay_model::Corner;
using overlay_model::Settings;
using overlay_model::When;

struct Line {
    wchar_t glyph = 0;            // Segoe Fluent Icons glyph before the text (0 = none)
    std::wstring text;
    COLORREF color = RGB(240, 240, 240);
    COLORREF glyphColor = RGB(240, 240, 240);
};

// `order`: the stacking order in a shared corner (krispy::AppId). `regValue`: the settings' value name under
// HKCU\Software\WirelessBattery (e.g. L"NowPlayingOverlay"). Reads the settings; creates the window when on.
void Init(HINSTANCE inst, int order, const wchar_t* regValue);
void Shutdown();
const Settings& Current();
// Reads the settings again (another copy or the hub changed them).
void Reload();

// What the overlay shows; nothing (an empty list) hides it.
void SetLines(const std::vector<Line>& lines);

// The "Game overlay" submenu added to `parent`; returns it so the app can append its own "what to show" items after a
// separator. Its own commands are firstId .. firstId + kMenuIds - 1: pass every command to Command().
constexpr UINT kMenuIds = 48;
HMENU AddMenu(HMENU parent, UINT firstId);
// Handles a command of that submenu (true, saved and applied), or false for any other command.
bool Command(UINT cmd);

}  // namespace game_overlay
