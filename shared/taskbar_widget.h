#pragma once
// A small widget on the taskbar for the Krispy tray apps (Pomodoro's countdown, To-do's next item), as flexible as
// the battery and Now Playing strips: next to the tray icons, at the left end, after the taskbar apps, in the middle,
// or wherever it is dragged on any taskbar; on the main taskbar, one other monitor's or every taskbar; or floating on
// the desktop. Three sizes, an optional plate behind it (for see-through taskbars), and a card with details while
// the mouse rests on it. The app paints the widget and the card; this module places, drags, saves and follows.
//
// Each strip is a layered child window of its taskbar (Shell_TrayWnd / Shell_SecondaryTrayWnd), placed with
// taskbar::ReadTaskbar() and strip_place, so it never covers the notification area, a task button or another Krispy
// strip (they all leave each other room, see taskbar.h), and is re-created after an Explorer restart. Floating, it
// is a topmost tool window. A message-only window follows the taskbars once a second while the widget is on;
// nothing runs while it is off. UI Automation (a few MB, to find Windows 11's task buttons) is loaded only for the
// spots that need it, not for the default one next to the tray icons.
#include <windows.h>

#include "tray_draw.h"

namespace taskbar_widget {

struct Callbacks {
    // The widget's size (pixels) at `dpi` (already scaled by the size setting) for a taskbar of that thickness (its
    // height, or its width when `vertical`). Floating, `vertical` is false.
    SIZE (*size)(int dpi, bool vertical, int thickness) = nullptr;
    // Paints the widget into `img` (transparent, or the plate). `hot`: the mouse in widget coordinates, or {-1, -1}.
    void (*paint)(tray_draw::Image& img, int dpi, POINT hot) = nullptr;
    // A left click (not a drag) at `at` (widget coordinates); `screen` is that strip's rectangle on the screen.
    void (*click)(POINT at, RECT screen) = nullptr;
    void (*menu)() = nullptr;              // right click
    void (*wheel)(int notches) = nullptr;  // the mouse wheel over it (+ up); optional
    // The hover card (optional): its content size at `dpi`, and its content painted into `box` of `img` (on the
    // card's background, which this module draws).
    SIZE (*cardSize)(int dpi) = nullptr;
    void (*cardPaint)(tray_draw::Image& img, int dpi, RECT box) = nullptr;
};

// Sets up the module (call once). `cls`: a window class name unique to the app. Placement settings are kept under
// HKCU\Software\WirelessBattery as `<prefix>Spot`, `<prefix>Along`, `<prefix>Monitor`, `<prefix>FloatX` / `FloatY`
// / `FloatMonitor`, `<prefix>Locked`, `<prefix>Plate`, `<prefix>Size`, `<prefix>Card`.
void Init(HINSTANCE inst, const wchar_t* cls, const wchar_t* prefix, const Callbacks& cb);
// Shows (creating the strips) or removes the widget.
void Show(bool on);
bool On();
// Paints again (what it shows changed), the card too, and places it.
void Refresh();
// Re-reads the placement settings (after another process changed them).
void ReloadSettings();

// The menu items for where and how it shows: "Position" (spots, monitors, lock, reset) and "Size" submenus, and
// "Background behind it" and "Show details on hover" checks, appended to `menu`. Ids firstId .. firstId + 63.
void AddMenu(HMENU menu, UINT firstId);
// Handles one of those ids (true), or returns false for any other.
bool Command(UINT cmd);

// Light (black text) or dark (white text) taskbar, as Windows reports it; the card follows it too.
bool LightTaskbar();

}  // namespace taskbar_widget
