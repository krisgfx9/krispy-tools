# Builds the rest of a Krispy Tools release, after BatteryHub's own build-installer.ps1:
#   dist\NowPlaying-, VolumeMixer-, Pomodoro- and Todo-<version>-portable.zip, dist\KrispyTools-Setup-<version>.exe,
#   dist\SHA256SUMS.txt over every asset the apps install from, and dist\krispy-tools.json (scripts\krispy-manifest.ps1).
# Needs: all six exes built (make / build.bat), dist\BatteryHub-Setup-<version>.exe and BatteryHub-<version>-portable.zip
# (apps\batteryhub\installer\build-installer.ps1), and Inno Setup 6 or 7.
# -Version: the release tag (v<Version>) and BatteryHub's version (its updater expects the two to match).
# -AppVersions: the other apps' versions when they differ, e.g. @{ KrispyTools = '1.1.0'; Todo = '1.0.0' };
#   an app left out gets -Version. Build each app with its own: build.bat <app> <version> stable.
# -SignCommand: as for BatteryHub's script (Authenticode for the exes, the setup and its uninstaller); optional.
param([string]$Version = "1.0.0", [hashtable]$AppVersions = @{}, [string]$SignCommand = "")
$ErrorActionPreference = "Stop"
$root = (Resolve-Path (Join-Path $PSScriptRoot '..\..\..')).Path  # the repository root
Set-Location $root
$semver = '^(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)$'
if ($Version -notmatch $semver) { throw 'Version must be MAJOR.MINOR.PATCH.' }
$known = 'NowPlaying', 'VolumeMixer', 'Pomodoro', 'Todo', 'KrispyTools'
foreach ($key in $AppVersions.Keys) {
    if ($known -notcontains $key) { throw "-AppVersions: unknown app '$key' (one of: $($known -join ', '))." }
    if ($AppVersions[$key] -notmatch $semver) { throw "-AppVersions: $key must be MAJOR.MINOR.PATCH." }
}
$ver = @{ BatteryHub = $Version }
foreach ($app in $known) { $ver[$app] = if ($AppVersions.ContainsKey($app)) { $AppVersions[$app] } else { $Version } }

$apps = 'NowPlaying', 'VolumeMixer', 'Pomodoro', 'Todo', 'KrispyTools'
foreach ($app in $apps) {
    $exe = Join-Path $root "$app.exe"
    if (-not (Test-Path $exe)) { throw "Build $app.exe first (make or build.bat)." }
    $info = [Diagnostics.FileVersionInfo]::GetVersionInfo($exe)
    # The stubs had no version resource yet; once an app has one it must match the release.
    if ($info.FileVersion -and $info.FileVersion -ne $ver[$app]) { throw "$app.exe is $($info.FileVersion), not $($ver[$app]). Rebuild before packaging." }
    if ($SignCommand) {
        if ($SignCommand -notmatch '\$f') { throw "-SignCommand needs `$f where the file name goes." }
        & cmd.exe /c ($SignCommand -replace '\$f', ('"' + $exe + '"'))
        if ($LASTEXITCODE -ne 0) { throw "Signing $app.exe failed." }
    }
}
foreach ($name in "BatteryHub-Setup-$Version.exe", "BatteryHub-$Version-portable.zip") {
    if (-not (Test-Path (Join-Path $root "dist\$name"))) { throw "dist\$name is missing: run apps\batteryhub\installer\build-installer.ps1 first." }
}

# Portable zips the hub installs from: flat, the exe and the licence (the hub ignores folders in a zip).
foreach ($app in 'NowPlaying', 'VolumeMixer', 'Pomodoro', 'Todo') {
    $stage = Join-Path $root "build\portable-$app"
    Remove-Item $stage -Recurse -Force -ErrorAction SilentlyContinue
    New-Item -ItemType Directory -Force $stage | Out-Null
    Copy-Item (Join-Path $root "$app.exe") $stage
    Copy-Item (Join-Path $root 'LICENSE') (Join-Path $stage 'LICENSE.txt')
    Compress-Archive -Path "$stage\*" -DestinationPath "dist\$app-$($ver[$app])-portable.zip" -Force
}

$iscc = foreach ($v in 7, 6) {
    foreach ($base in ${env:ProgramFiles(x86)}, $env:ProgramFiles, "$env:LOCALAPPDATA\Programs") { "$base\Inno Setup $v\ISCC.exe" }
}
$iscc = $iscc | Where-Object { Test-Path $_ } | Select-Object -First 1
if (-not $iscc) { $iscc = (Get-Command ISCC.exe -ErrorAction SilentlyContinue).Source }
if (-not $iscc) { throw "Inno Setup not found (https://jrsoftware.org/isdl.php)." }
$isccArgs = @("/DAppVersion=$($ver.KrispyTools)")
# Quotes go to ISCC as $q: Windows PowerShell 5.1 breaks an argument that holds both spaces and quotes.
if ($SignCommand) { $isccArgs += "/DSign", ("/Ssign=" + $SignCommand.Replace('"', '$q')) }
& $iscc @isccArgs (Join-Path $PSScriptRoot "KrispyTools.iss")
if ($LASTEXITCODE -ne 0) { throw "ISCC failed." }

# One checksum list for the whole release (it replaces the BatteryHub-only list): BatteryHub's updater looks up its
# setup in it, the hub its zips and its own setup. The maintainer signs it (scripts\sign-release.ps1).
$names = "BatteryHub-Setup-$Version.exe", "BatteryHub-$Version-portable.zip", "NowPlaying-$($ver.NowPlaying)-portable.zip",
         "VolumeMixer-$($ver.VolumeMixer)-portable.zip", "Pomodoro-$($ver.Pomodoro)-portable.zip", "Todo-$($ver.Todo)-portable.zip",
         "KrispyTools-Setup-$($ver.KrispyTools).exe"
$sums = foreach ($name in $names) {
    "$((Get-FileHash (Join-Path 'dist' $name) -Algorithm SHA256).Hash.ToLower())  $name"
}
[IO.File]::WriteAllText((Join-Path $root 'dist\SHA256SUMS.txt'), (($sums -join "`n") + "`n"), (New-Object Text.UTF8Encoding($false)))
& (Join-Path $root 'scripts\krispy-manifest.ps1') -Version $Version -AppVersions $AppVersions -Dist (Join-Path $root 'dist')
Write-Host "Done: dist\KrispyTools-Setup-$($ver.KrispyTools).exe, the Now Playing, Volume Mixer, Pomodoro and To-do zips, SHA256SUMS.txt and krispy-tools.json"
