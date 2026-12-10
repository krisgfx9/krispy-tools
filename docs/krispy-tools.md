# Krispy Tools

Krispy Tools is the hub for a small suite of Windows taskbar apps. Each app is its own program, and you can
install it on its own. The apps work together when more than one is running.

| App | Exe | What it does |
|---|---|---|
| **Krispy Tools** (hub) | `KrispyTools.exe` | Installs, updates, starts and removes the apps; one place to reach each app's settings |
| **BatteryHub** | `BatteryHub.exe` | Battery levels and everything about wireless devices (strip, tray icons, history, dashboard, alerts) |
| **Now Playing** | `NowPlaying.exe` | Cover art, title and media buttons for what Windows is playing, on the taskbar or floating |
| **Volume Mixer** | `VolumeMixer.exe` | Per-app volume flyout, the tray mixer icon with wheel volume, "Remember app volumes" |
| **Pomodoro** | `Pomodoro.exe` | A focus timer in the tray and on the taskbar: minutes and seconds left (minimal with a thin progress line, or a pill that fills in the phase colour), click to start / pause, scroll for a minute more or less, sounds, a daily goal, a settings page with a 7-day chart |
| **To-do** | `Todo.exe` | A to-do list in the tray with reminders: the next item on a taskbar widget and in the tooltip, open items on the badge (red when overdue), tick them off from the menu or a small list window, quick add from anywhere (Ctrl+Alt+T), repeating items, snooze from a reminder card, a settings page |

## Rules every app follows

- **Lightweight.** Plain C++17 / Win32, static MinGW build, no runtime, no webview, no .NET, no service. Keep each
  exe in the hundreds of KB and the idle RAM in single-digit MB. The hub is not resident: it opens, does its job
  and exits. Startup with Windows is per app.
- **Sync without a hub process.** Apps find and talk to each other through `shared/krispy_sync.h`: known main
  window classes, one registered message (`KrispyTools.Sync.v1`) and `WM_COPYDATA` payloads. Any app works alone;
  every cross-app feature degrades quietly when the other app is not running.
- **Settings stay where they were.** `HKCU\Software\WirelessBattery`, same value names, so people updating from
  the single-app BatteryHub keep their Now Playing and mixer settings. Install state:
  `HKCU\Software\KrispyTools\Apps\<id>` (`InstallDir`, `Version`).
- **Same look.** Shared i18n (`lang/*.txt` hold the strings of every app), the taskbar's light / dark theme and
  accent colour, per-monitor DPI.

## Cross-app behaviour

| When | What happens |
|---|---|
| Two strips on one taskbar | Each strip has the `KrispyToolsStrip` window property. Placement treats the other app's strip as occupied space, and `CoveredByOthers` ignores it, so they never fight over z-order. A strip that moves posts `StripMoved` so the other one re-places at once. |
| Now Playing speaker button | Sends `OpenAppVolume` to Volume Mixer, which opens the one-app popup. Without Volume Mixer running, the button is hidden. Wheel volume on the strip still works, because Now Playing links the shared `app_volume` core. |
| Hub updates / removes an app | Posts `Quit` to it, waits for its window to go, replaces or removes the files, restarts it if it was running, then posts `AppsChanged` to everyone. |
| Hub "Settings" button for an app | Posts `OpenSettings`; the app shows its own menu by the cursor. |

## Repository layout

```
apps/
  batteryhub/     BatteryHub: src/ (main, widget, devices, drivers/, linux/, windows/, history, dashboard...),
                  res/, installer/, msix/, linux/ (the Linux port's desktop file, udev rule and Makefile)
  nowplaying/     Now Playing: src/ (now_playing, media_session, main), res/
  volumemixer/    Volume Mixer: src/ (volume_popup, main), res/
  pomodoro/       Pomodoro: src/ (pomodoro_model.h, main), res/
  todo/           To-do: src/ (todo_model.h, main), res/
  krispytools/    the hub: src/, res/ (installer/ for the Krispy Tools setup comes with the hub)
shared/           code more than one app uses: krispy_sync.h, taskbar (reading the taskbars for a strip),
                  strip_place.h, app_volume core, i18n, updater and signature check, icon_image, memory_trim.h,
                  tray_basics.h and tray_draw.h (a small tray app's basics and hand-drawn tray icons),
                  taskbar_widget (a small app's strip on the taskbar), settings_page.h (a one-page settings window),
                  packaged.h, app_version.h, native/ (composition helpers)
bucket/           the Scoop manifest (stays at the root: Scoop reads bucket/ of the repository)
lang/             UI strings for every app
tests/            unit tests for every app and for shared/
build.bat         builds every app (or one: build.bat batteryhub; build.bat [app] version [channel])
```

Each app compiles every `.cpp` in its `apps/<app>/src/` (BatteryHub also `drivers/`) with `-Ishared`; `shared/*.cpp`
is built once into `build/libkrispyshared.a`, so an app links only the shared code it uses. Code in an app folder
includes shared headers by bare name (`#include "taskbar.h"`) and never another app's folder, except for the
moves still under way (marked "until ..." in `build.bat`, the `Makefile` and the includes).

### Taskbar reading (`shared/taskbar.h`)

Every strip window calls `taskbar::MarkStrip()` after it is created (sets `kStripProp`). `CoveredByOthers()` ignores
this process's windows and every Krispy strip; `OtherAppWidgets()` ("Make room") never steps past a Krispy strip;
`ReadTaskbar(bar, out, withStrips, ownClass)` reports the strips of every Krispy app on `bar` (found by property, in
any process) as taken space, except windows of class `ownClass`. The UI Automation lookup thread lives in the module:
`WatchMainTaskbar()` (the main taskbar a strip sits on, for its Widgets button and vertical button column),
`SetMeasureMain()` / `SetMeasureSecondary()` / `MeasureTaskbars()` (which taskbars to measure), read back with
`SpanOf()`, `MainColumn()` and `WidgetsButtonRect()`; none of them blocks. Monitors: `OtherTaskbars()`,
`OtherMonitors()`, `FindMonitor()`, `MonitorIdOf()`, `TaskbarMonitorId()`, `MonitorLabel()`, DisplayFusion's taskbars
(`SetDisplayFusionTaskbars()`). `AccentColor()` is the taskbar's accent colour.

## The hub (`KrispyTools.exe`)

One small Win32 window (per-monitor DPI, light / dark like Windows, the shared i18n with only the hub's phrases
built in: `scripts/hub-languages.ps1`). A row per app: icon, name, description, installed and latest version, and
**Install** / **Update**, **Open**, **Settings** (posts `OpenSettings`, starting the app first if needed),
**Start with Windows** (the app's HKCU `Run` value: `WirelessBattery` for BatteryHub as before, `KrispyNowPlaying`,
`KrispyVolumeMixer`, `KrispyPomodoro`, `KrispyTodo`) and **Uninstall**; **Update all** when something is newer. Single instance (a second start
brings the window forward); closing the window ends the process. About 290 KB.

Command line: `--install <ids>`, `--update-all`, `--uninstall <ids>` (ids: `batteryhub,nowplaying,volumemixer,pomodoro,todo`
or `all`). The window opens and shows the work. For tests only: `--silent` (no window; exit code 0 done, 1 failed, 2 a
hub already runs), `--no-start`, `--manifest <file>` (manifest and assets from that folder, not GitHub), and the
environment variable `KRISPY_TOOLS_TEST_ROOT=<folder>` (installs under `<folder>\Programs`, keys under
`HKCU\Software\KrispyTools\Test`, no BatteryHub-Setup detection). Development builds also accept a test release
key from `KRISPY_TOOLS_TEST_KEY`. `tests/krispy_install_test.ps1` uses all of them.

### Install and update

- **Where.** Per user, no administrator rights: `%LOCALAPPDATA%\Programs\KrispyTools\<id>\`. If the hub's install
  key (`HKCU\Software\KrispyTools\Apps\<id>`: `InstallDir`, `Version`, `Files`) points at a folder with the exe,
  that folder. For BatteryHub, an existing BatteryHub-Setup install (its Inno uninstall key) is managed where it is:
  updated in place from the zip when the folder is writable (Apps & features then shows the new version), or with
  its own signed setup (`/SILENT /ALLUSERS`, UAC prompt) when it was installed for all users. The decision is
  `hub::Decide` (`apps/krispytools/src/manifest.cpp`, unit-tested).
- **What.** Each app ships as a flat portable zip (`<App>-<version>-portable.zip`: the exe and its licence files;
  BatteryHub also `headsetcontrol.exe`). The hub unpacks it with Windows' own `tar.exe` (bsdtar, in System32 since
  Windows 10 1803), so the hub carries no zip code, and BatteryHub's zip (which it needs for HeadsetControl) is the
  same file people already download. Folders in a zip are ignored.
- **Checks.** The size and SHA-256 must match the manifest, and that hash must be listed for that exact file name in
  the release's `SHA256SUMS.txt`, signed with the release key (`shared/update_download.h` `SignedFile`, the same
  check BatteryHub's updater uses). Downloads use the same WinHTTP code (allowed GitHub hosts, every redirect
  checked).
- **Steps.** Download and check into `%LOCALAPPDATA%\KrispyTools\downloads\<random>`, unpack, post `Quit` to the
  app if this copy runs (then `WM_CLOSE` for builds from before the suite) and wait for its process to end, move the
  new files in (the old ones are kept as `*.krispy-old` until every file moved, and put back on a failure), write
  the install key, start the app again if it ran (a fresh install starts it too), post `AppsChanged` to everyone.
- **Uninstall.** `Quit`, remove the `Run` value if it starts this copy, delete the files listed in the install key
  (nothing else; the folder only when empty), delete the key. A BatteryHub-Setup install runs its own uninstaller.
  Settings under `HKCU\Software\WirelessBattery` are kept.
- **The hub itself** (official builds only): **Update all** also downloads and checks `KrispyTools-Setup-<v>.exe`,
  starts it with `/SILENT /KRISPYUPDATE=1` and exits; the setup opens the hub again.

### Krispy Tools setup

`apps/krispytools/installer/KrispyTools.iss`: per user by default (an all-users install is offered like
BatteryHub's), installs `KrispyTools.exe` and a Start menu shortcut, and has a page to tick the apps to install now.
It then runs `KrispyTools.exe --install <ticked ids>` as the signed-in user. Removing Krispy Tools leaves the apps.

## Releases

One GitHub release carries every app: BatteryHub's setup and zip, the Now Playing, Volume Mixer, Pomodoro and
To-do zips,
`KrispyTools-Setup-<v>.exe`, one `SHA256SUMS.txt` over all of them (which the maintainer signs, as before:
`docs/releasing.md`) and `krispy-tools.json`. CI builds them (`.github/workflows/build.yml`:
`apps/batteryhub/installer/build-installer.ps1`, then `apps/krispytools/installer/build-installer.ps1`, which also
runs `scripts/krispy-manifest.ps1`). BatteryHub's own updater and `BatteryHub-Setup-*.exe` keep working for people
who never install the hub. The hub reads `https://github.com/<repo>/releases/latest/download/krispy-tools.json`.

### `krispy-tools.json`

```json
{
  "format": 1,
  "tag": "v1.4.0",
  "sums": "https://github.com/krisgfx9/Wireless-Device-Battery-Monitor/releases/download/v1.4.0/SHA256SUMS.txt",
  "signature": "https://github.com/krisgfx9/Wireless-Device-Battery-Monitor/releases/download/v1.4.0/SHA256SUMS.txt.sig",
  "apps": {
    "krispytools": { "version": "1.4.0", "asset": "KrispyTools-Setup-1.4.0.exe", "url": "<base>KrispyTools-Setup-1.4.0.exe",
                     "sha256": "<64 lower-case hex>", "size": 1234567 },
    "batteryhub":  { "version": "1.4.0", "asset": "BatteryHub-1.4.0-portable.zip", "url": "<base>BatteryHub-1.4.0-portable.zip",
                     "sha256": "...", "size": 1234567,
                     "setup": { "asset": "BatteryHub-Setup-1.4.0.exe", "url": "<base>BatteryHub-Setup-1.4.0.exe",
                                "sha256": "...", "size": 2345678 } },
    "nowplaying":  { "version": "1.4.0", "asset": "NowPlaying-1.4.0-portable.zip", "url": "...", "sha256": "...", "size": 1 },
    "volumemixer": { "version": "1.4.0", "asset": "VolumeMixer-1.4.0-portable.zip", "url": "...", "sha256": "...", "size": 1 }
  }
}
```

`<base>` is `https://github.com/<repo>/releases/download/<tag>/`. The hub rejects the file unless `format` is 1, the
tag is a `vX.Y.Z` version and `sums` / `signature` are exactly `<base>SHA256SUMS.txt(.sig)`; an app entry counts only
when its asset name is `<App>-<version>-portable.zip` (the hub: `KrispyTools-Setup-<version>.exe`), its URL is
`<base>` + that name, the hash is 64 lower-case hex digits and the size 1 byte to 100 MB. Unknown app ids are ignored,
and an app's version may lag the tag. There is no signature per entry: CI cannot sign (the release key never leaves
the maintainer's PC), so every entry's hash is checked against the one signed `SHA256SUMS.txt`, and the manifest
itself needs no trust.
