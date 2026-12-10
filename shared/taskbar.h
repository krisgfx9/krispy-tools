#pragma once
// Reading the Windows taskbars, for any Krispy Tools app that puts a strip on them (BatteryHub's battery strip,
// the Now Playing strip). Where the clock, the taskbar apps, the Widgets button and other apps' widgets are, which
// taskbars exist and which monitor each one is on, and the taskbar's accent colour.
//
// Windows 11 keeps its taskbar buttons in XAML, so only UI Automation knows where they are. UI Automation calls go
// to Explorer and wait for its UI thread, while a strip is a child window of the taskbar, so Explorer in turn waits
// for the strip's UI thread: making those calls from the UI thread deadlocks both. They run on a lookup thread of
// this module (started on first use, owns no windows); the functions below never block on it, they read its last
// results.
//
// Strips of every Krispy app carry krispy::kStripProp (MarkStrip): they are never "another app's widget" to step
// past, never count as covering one another (CoveredByOthers), and ReadTaskbar() reports them as taken space.
#include <windows.h>

#include <string>
#include <vector>

#include "strip_place.h"

namespace taskbar {

// ---- small helpers ----
inline bool IsVertical(const RECT& r) { return r.bottom - r.top > r.right - r.left; }
// Start and end of a rectangle along a taskbar's length: x for a horizontal bar, y for a vertical one.
inline int Lo(const RECT& r, bool vertical) { return vertical ? r.top : r.left; }
inline int Hi(const RECT& r, bool vertical) { return vertical ? r.bottom : r.right; }
// A Windows 11 (XAML) taskbar: its buttons have no child windows.
bool IsXamlTaskbar(HWND bar);

// Sets krispy::kStripProp on a strip window (call right after creating it; removed again in WM_NCDESTROY by
// UnmarkStrip).
void MarkStrip(HWND strip);
void UnmarkStrip(HWND strip);

// ---- the lookup thread's measurements ----
// Where a Windows 11 taskbar's clock, Widgets button and task buttons are (AutomationIds "SystemTrayIcon",
// "WidgetsButton", "StartButton", class "Taskbar.TaskListButtonAutomationPeer"; found by PR #107).
// On a vertical (left / right) taskbar "left/right" below read as "top/bottom": positions run along the bar.
struct Span {
    HWND bar = nullptr;
    bool measured = false;   // UI Automation answered for this taskbar
    bool hasClock = false;   // the clock can be turned off on secondary taskbars
    int clockLeft = 0;       // screen x (y on a vertical bar)
    bool hasWidgets = false; // Widgets (weather) button
    RECT widgets{};          // bounding rectangle of WidgetsButton (screen coords)
    bool hasTasks = false;
    int tasksRight = 0;      // right (bottom) edge of the last task button before the clock (screen x / y)
    bool hasFirst = false;
    int firstLeft = 0;       // left edge of the leftmost Start or task button (screen x), for the far-left spot
    // Right-to-left taskbars (Arabic, Hebrew; from PR #2853): the clock sits at the left end. clockRight is the
    // clock area's right edge, rtlTasksLeft the left edge of the nearest task button to its right (horizontal only).
    bool rtl = false;
    int clockRight = 0;
    bool hasRtlTasks = false;
    int rtlTasksLeft = 0;
    // Everything from Start to the last task button, along the bar (any direction), for ReadTaskbar().
    bool hasApps = false;
    int appsLo = 0, appsHi = 0;
};

// A left / right Windows 11 main taskbar: the screen-y range its XAML buttons (Start, search, task buttons) take
// above the notification area.
struct Column {
    HWND bar = nullptr;
    bool measured = false;  // UI Automation answered for this taskbar
    bool any = false;       // at least one button found
    int top = 0, bottom = 0;
};

// The main taskbar a strip sits on (null when there is none): its Widgets button is looked up, and on a vertical
// Windows 11 bar its button column. The last Widgets button rectangle is kept for its taskbar.
void WatchMainTaskbar(HWND bar);
// Also measure (Span) the watched main taskbar (for the far-left spots) / every secondary taskbar.
void SetMeasureMain(bool on);
void SetMeasureSecondary(bool on);
// Further taskbars to measure for ReadTaskbar() (e.g. those the Now Playing strip sits on); empty to stop.
void MeasureTaskbars(const std::vector<HWND>& bars);
// The last Widgets button rectangle on the watched main taskbar (screen), empty when unknown.
RECT WidgetsButtonRect();
// The last measurement of `bar`; false when there is none (check Span::measured too).
bool SpanOf(HWND bar, Span& out);
// The last button column of the watched main taskbar (Column::bar says which).
Column MainColumn();

// ---- placing a strip ----
// Reads what is on `bar` (screen coordinates) to place a strip there with strip_place::Place(): the notification
// area / clock, the taskbar apps (Windows 11, from the lookup thread), and what must stay uncovered: the Widgets
// button, News and Interests, Windows 10's Start button, other apps' widgets while "Make room" is on, and (with
// `withStrips`) the strips of every Krispy app on it except those of window class `ownClass` (the caller's own).
// Never blocks; false when the taskbar is gone or hidden.
bool ReadTaskbar(HWND bar, strip_place::Taskbar& out, bool withStrips = true, const wchar_t* ownClass = nullptr);
// "Make room for other taskbar widgets" (on by default): ReadTaskbar() reports other apps' widgets.
void SetMakeRoom(bool on);
bool MakeRoom();
// Other apps' small widgets on `bar` (screen rectangles): the taskbar's own child windows, and (from PR #1970)
// top-level windows of other apps that float over the taskbar, lying entirely inside `barRect`. Explorer's windows,
// this process's windows and every Krispy strip never count.
std::vector<RECT> OtherAppWidgets(HWND bar, const RECT& barRect, bool vertical);
// True when a window sits above `w` among its siblings that belongs to another process and is not a Krispy strip:
// strips never count, or each would keep raising itself over the other and both would flicker.
bool CoveredByOthers(HWND w);

// ---- taskbars and monitors ----
// DisplayFusion's own taskbars (on monitors without a Windows taskbar) count as other monitors' taskbars (opt-in,
// off by default).
void SetDisplayFusionTaskbars(bool on);
bool DisplayFusionTaskbarsOn();
bool IsDisplayFusionTaskbar(HWND w);
// DisplayFusion's visible taskbars; only looked for while the option is on, or with `always`.
std::vector<HWND> DisplayFusionTaskbars(bool always = false);
// True while DisplayFusion shows at least one of its taskbars (whether or not the option is on).
bool DisplayFusionRunning();
// The other monitors' taskbars (visible Shell_SecondaryTrayWnd, then DisplayFusion's on monitors without one),
// unsorted. `mainBar`: the main taskbar whose monitor is taken (null = Shell_TrayWnd).
std::vector<HWND> OtherTaskbars(HWND mainBar = nullptr);
// A monitor's lasting id: its device interface name, which survives reboots, Explorer restarts and Windows
// renumbering the displays (falls back to "\\.\DISPLAYn"). For a monitor or a taskbar on it.
std::wstring MonitorIdOf(HMONITOR mon);
std::wstring TaskbarMonitorId(HWND bar);
// "Display 3 (right)": the number Windows gives the display and where it sits next to the main one.
std::wstring MonitorLabel(HWND bar);
struct MonitorOption {
    std::wstring id;     // lasting monitor identity, stored in the settings
    std::wstring label;  // "Display 3 (right)"
};
// The monitors other than the main one that have a taskbar (empty with one monitor), sorted by label.
std::vector<MonitorOption> OtherMonitors(HWND mainBar = nullptr);
// Index of the chosen monitor in `ids`, or -1 when it is not connected. A saved id that matches no monitor exactly
// still matches the only connected monitor of the same model: a laptop panel's id changes when a MUX / Advanced
// Optimus switch moves it to the other GPU.
int FindMonitor(const std::vector<std::wstring>& ids, const std::wstring& choice);

// The taskbar's accent colour while "Show accent colour on Start and taskbar" is on; false when it is off.
bool AccentColor(COLORREF& c);

}  // namespace taskbar
