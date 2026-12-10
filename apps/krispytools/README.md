# Krispy Tools

[![Support me on Ko-fi](https://img.shields.io/badge/Ko--fi-Support%20me-FF5E5B?logo=ko-fi&logoColor=white)](https://ko-fi.com/krisgfx)
[![Donate with PayPal](https://img.shields.io/badge/PayPal-Donate-00457C?logo=paypal&logoColor=white)](https://www.paypal.com/paypalme/krisgfx)
[![GitHub Sponsors](https://img.shields.io/badge/GitHub-Sponsor-EA4AAA?logo=githubsponsors&logoColor=white)](https://github.com/sponsors/krisgfx9)
[![Join our Discord](https://img.shields.io/badge/Discord-Join%20us-5865F2?logo=discord&logoColor=white)](https://discord.gg/ZgDDUPP8ye)
[![Star on GitHub](https://img.shields.io/github/stars/krisgfx9/krispy-tools?style=flat&logo=github&label=Star)](https://github.com/krisgfx9/krispy-tools)
[![Share on Reddit](https://img.shields.io/badge/Reddit-Share-FF4500?logo=reddit&logoColor=white)](https://www.reddit.com/submit?url=https%3A%2F%2Fgithub.com%2Fkrisgfx9%2Fkrispy-tools&title=Krispy%20Tools%3A%20small%20Windows%20taskbar%20apps%20that%20work%20together%2C%20plus%20a%20tiny%20hub%20that%20installs%20them)
[![Report a bug](https://img.shields.io/badge/Report-a%20bug-2EA44F?logo=github&logoColor=white)](https://github.com/krisgfx9/krispy-tools/issues/new)
[![Help translate](https://img.shields.io/badge/Help-translate-6F42C1?logo=googletranslate&logoColor=white)](https://github.com/krisgfx9/Wireless-Device-Battery-Monitor/pull/129)

Small Windows taskbar apps that work together, and `KrispyTools.exe`, the hub that installs, updates, starts and
removes them. Plain C++ / Win32: no runtime, no webview, no .NET, no service. The hub is about 290 KB and is not
resident: it opens, does its job and exits. Each app is its own small program that you can install on its own.

<!-- Screenshot: the hub window with a row per app. Save it as docs/krispytools.png and uncomment:
![Krispy Tools](../../docs/krispytools.png)
-->

## The apps

| App | What it does |
|---|---|
| [BatteryHub](https://github.com/krisgfx9/Wireless-Device-Battery-Monitor) | Battery levels of wireless mice, keyboards, headsets and controllers: a taskbar strip, tray icons, history, alerts |
| [Now Playing](https://github.com/krisgfx9/krispy-now-playing-on-taskbar) | Cover art, title and media buttons for what Windows is playing, on the taskbar or floating |
| [Volume Mixer](https://github.com/krisgfx9/krispy-taskbar-volume-mixer) | Per-app volume one click away from the tray, with wheel volume and "Remember app volumes" |
| [Pomodoro](https://github.com/krisgfx9/krispy-taskbar-pomodoro) | A focus timer in the tray and on the taskbar, with sounds, a daily goal and a 7-day chart |
| [To-do](https://github.com/krisgfx9/krispy-taskbar-todo) | A to-do list with reminders in the tray and on the taskbar, quick add from anywhere (Ctrl+Alt+T) |

Every app works alone. When more than one runs, they make room for each other on the taskbar and talk through
one registered window message (Now Playing's speaker button opens Volume Mixer's slider, for example).

## Download

- **[Latest release](https://github.com/krisgfx9/krispy-tools/releases/latest)**: `KrispyTools-<version>-portable.zip`.
  Unzip it anywhere and run `KrispyTools.exe`; no installer, no administrator rights.
- Each app also has its own release with a portable zip, if you want just one app without the hub (links in the
  table above).

When the hub installs or updates an app, it checks every download: the size and SHA-256 must match the release's
`SHA256SUMS.txt`, and that list must be signed with the release key.

## Using the hub

One window with a row per app: icon, name, what it does, the installed and the latest version, and

- **Install** / **Update** (and **Update all** when something is newer),
- **Open**, **Settings** (the app's own settings; starts the app first if needed),
- **Start with Windows** (per app),
- **Uninstall** (removes the app's files; its settings are kept).

The hub follows Windows' light / dark mode and your language. Starting it again brings the open window forward;
closing the window ends it.

Command line: `KrispyTools.exe --install <ids>`, `--update-all`, `--uninstall <ids>`, with ids from
`batteryhub,nowplaying,volumemixer,pomodoro,todo` or `all`.

## Where things go

- Apps: `%LOCALAPPDATA%\Programs\KrispyTools\<id>\`, per user. An existing BatteryHub-Setup install is updated where
  it is.
- Install state: `HKCU\Software\KrispyTools\Apps\<id>` (`InstallDir`, `Version`, `Files`).
- App settings: `HKCU\Software\WirelessBattery` (the names BatteryHub used, so nothing is lost when updating from it).
- Start with Windows: `HKCU\...\CurrentVersion\Run`, values `WirelessBattery`, `KrispyNowPlaying`,
  `KrispyVolumeMixer`, `KrispyPomodoro`, `KrispyTodo`.

How install, update, the release manifest (`krispy-tools.json`) and the app-to-app messages work in detail:
[docs/krispy-tools.md](../../docs/krispy-tools.md).

## Build from source

MinGW-w64 (`g++`, `windres`, `ar` on `PATH`; MSYS2's `mingw-w64-x86_64-gcc` works) and Windows PowerShell:

```powershell
build.bat krispytools
```

or `make KrispyTools.exe` from an MSYS2 shell. `build.bat krispytools 1.2.3 stable` stamps a version. The setup:
`apps\krispytools\installer\build-installer.ps1` (needs Inno Setup and every app built).

Code: `src/main.cpp` (the window and the command line), `src/install.*` (download, check, unpack, replace, the
install key), `src/manifest.*` (reading and checking `krispy-tools.json`, unit-tested in
`tests/krispy_manifest_test.cpp`), `res/` (icon, manifest, version), `installer/` (Inno Setup). The install path is
tested end to end by `tests/krispy_install_test.ps1`.

## Issues and contributions

Found a bug in the Krispy Tools hub or have an idea? [Open an issue](https://github.com/krisgfx9/krispy-tools/issues) here.
[Pull requests](https://github.com/krisgfx9/krispy-tools/pulls) are welcome here too.

How a pull request gets in: every Krispy app is developed in [Wireless-Device-Battery-Monitor](https://github.com/krisgfx9/Wireless-Device-Battery-Monitor), and this
repository is updated from it automatically. A pull request here is reviewed here, then applied to the main
repository with you as the author. The PR closes with a link to that commit, and your change shows up here at the
next sync.

Changes to `shared/` (code several apps use) or to more than one app: please open them on the
[main repository](https://github.com/krisgfx9/Wireless-Device-Battery-Monitor) instead, so their effect on every app can be seen. BatteryHub's issues live there too.

## Support

Krispy Tools is free and open source. If it's useful to you, you can support it on [Ko-fi](https://ko-fi.com/krisgfx),
[PayPal](https://www.paypal.com/paypalme/krisgfx) or [GitHub Sponsors](https://github.com/sponsors/krisgfx9). It helps
me keep my apps free alongside my studies. Not able to donate? A ⭐ star, sharing it, or reporting a bug helps just as
much. Questions and ideas are welcome on [Discord](https://discord.gg/ZgDDUPP8ye).

## Part of Krispy Tools

| | App | Repository |
|---|---|---|
| **▶** | **Krispy Tools** (hub) | **[krispy-tools](https://github.com/krisgfx9/krispy-tools)** |
| | BatteryHub | [Wireless-Device-Battery-Monitor](https://github.com/krisgfx9/Wireless-Device-Battery-Monitor) |
| | Now Playing | [krispy-now-playing-on-taskbar](https://github.com/krisgfx9/krispy-now-playing-on-taskbar) |
| | Volume Mixer | [krispy-taskbar-volume-mixer](https://github.com/krisgfx9/krispy-taskbar-volume-mixer) |
| | Pomodoro | [krispy-taskbar-pomodoro](https://github.com/krisgfx9/krispy-taskbar-pomodoro) |
| | To-do | [krispy-taskbar-todo](https://github.com/krisgfx9/krispy-taskbar-todo) |

All of them: [topic `krispy-tools`](https://github.com/topics/krispy-tools) · GPL-3.0
