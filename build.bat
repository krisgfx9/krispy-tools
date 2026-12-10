@echo off
rem Builds the Krispy Tools apps with MinGW-w64 (g++ and windres on PATH):
rem   build.bat                         every app: BatteryHub.exe, NowPlaying.exe, VolumeMixer.exe, Pomodoro.exe, Todo.exe,
rem                                     KrispyTools.exe
rem   build.bat batteryhub              one app (batteryhub, nowplaying, volumemixer, pomodoro, todo, krispytools; "all" = every app)
rem   build.bat [app] version [channel] stamps the version (default 0.0.0, channel dev), e.g. build.bat 1.2.3 stable
rem Each app compiles every .cpp in apps\<app>\src\ (and BatteryHub its drivers\), so a new file needs no change here.
rem shared\*.cpp is built once into build\libkrispyshared.a: an app links only the shared code it uses.
setlocal enabledelayedexpansion
cd /d "%~dp0"
set "APP=all"
for %%a in (all batteryhub nowplaying volumemixer pomodoro todo krispytools) do if /i "%~1"=="%%a" set "APP=%%a"
if /i "%~1"=="%APP%" shift
set "APP_VERSION=%~1"
if not defined APP_VERSION set "APP_VERSION=0.0.0"
set "APP_CHANNEL=%~2"
if not defined APP_CHANNEL set "APP_CHANNEL=dev"
if not exist build mkdir build
powershell.exe -NoProfile -ExecutionPolicy Bypass -File scripts\generate-version.ps1 -Version "%APP_VERSION%" -Channel "%APP_CHANNEL%" || exit /b 1
rem Every lang\*.txt is a built-in UI language: joined into one resource, each after an "@file <name>" line.
(for %%f in (lang\*.txt) do (echo @file %%~nf& type "%%f"& echo.)) > build\languages.txt
rem The hub keeps only its own phrases of them (KrispyTools.exe stays small). Only when the hub is built, so a tree
rem with one app (an app's own repository) builds without apps\krispytools.
set "HUBLANG="
if /i "%APP%"=="all" set "HUBLANG=1"
if /i "%APP%"=="krispytools" set "HUBLANG=1"
if defined HUBLANG (powershell.exe -NoProfile -ExecutionPolicy Bypass -File scripts\hub-languages.ps1 || exit /b 1)

set CXXFLAGS=-std=c++17 -Os -municode -ffunction-sections -fdata-sections ^
    -D_WIN32_WINNT=0x0A00 -DWINVER=0x0A00 -Wall -Wno-missing-field-initializers
set LDFLAGS=-municode -mwindows -static -s -Wl,--gc-sections
set LIBS=-lhid -lsetupapi -lcfgmgr32 -lole32 -loleaut32 -lcomctl32 -lgdi32 -lruntimeobject -lws2_32 -lwinhttp -lbcrypt -lversion -lbluetoothapis -ld3d11 -ldxgi -ld2d1 -ldcomp -ldwmapi -lwinmm

if exist build\shared rmdir /s /q build\shared
mkdir build\shared
pushd build\shared
g++ %CXXFLAGS% -I..\..\shared -c ..\..\shared\*.cpp || (popd & exit /b 1)
popd
if exist build\libkrispyshared.a del build\libkrispyshared.a
ar rcs build\libkrispyshared.a build\shared\*.o || exit /b 1

if /i "%APP%"=="all" (call :app batteryhub BatteryHub "" || exit /b 1)
if /i "%APP%"=="batteryhub" (call :app batteryhub BatteryHub "" || exit /b 1)
rem Now Playing: its own sources only (the speaker button sends OpenAppVolume to Volume Mixer).
if /i "%APP%"=="all" (call :app nowplaying NowPlaying "" || exit /b 1)
if /i "%APP%"=="nowplaying" (call :app nowplaying NowPlaying "" || exit /b 1)
for %%a in (volumemixer:VolumeMixer pomodoro:Pomodoro todo:Todo krispytools:KrispyTools) do (
    for /f "tokens=1,2 delims=:" %%b in ("%%a") do (
        if /i "%APP%"=="all" (call :app %%b %%c "" || exit /b 1)
        if /i "%APP%"=="%%b" (call :app %%b %%c "" || exit /b 1)
    )
)
exit /b 0

rem :app <folder> <exe name> "<extra sources>"
:app
set "DIR=apps\%~1"
rem build\<app>_languages.txt: only the phrases of this app (an app's app.rc picks it or the full languages.txt).
rem Volume Mixer links no shared code with phrases of its own but the game overlay's (the updater's are not in it).
set "LANGSRC=%DIR%\src,shared"
if /i "%~1"=="volumemixer" set "LANGSRC=%DIR%\src,shared\game_overlay.cpp"
rem Pomodoro and To-do: their own sources and the taskbar widget (with its monitor names).
if /i "%~1"=="pomodoro" set "LANGSRC=%DIR%\src,shared\taskbar_widget.cpp,shared\taskbar.cpp"
if /i "%~1"=="todo" set "LANGSRC=%DIR%\src,shared\taskbar_widget.cpp,shared\taskbar.cpp"
if /i "%~1"=="nowplaying" set "LANGSRC=%DIR%\src,shared\taskbar.cpp,shared\app_volume.cpp,shared\game_overlay.cpp"
powershell.exe -NoProfile -ExecutionPolicy Bypass -File scripts\filter-languages.ps1 -In build\languages.txt -Out build\%~1_languages.txt -Sources %LANGSRC% || exit /b 1
windres -i %DIR%\res\app.rc -o build\%~1_res.o --include-dir %DIR%\res --include-dir build || exit /b 1
set SOURCES=%~3
for %%f in (%DIR%\src\*.cpp %DIR%\src\drivers\*.cpp) do set SOURCES=!SOURCES! %%f
g++ %CXXFLAGS% %LDFLAGS% -Ishared !SOURCES! build\%~1_res.o -o %~2.exe -Lbuild -lkrispyshared %LIBS% || exit /b 1
echo Built %~2.exe
exit /b 0
