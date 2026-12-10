# Writes krispy-tools.json, the Krispy Tools release manifest (format in docs\krispy-tools.md), from the built files:
#   powershell -ExecutionPolicy Bypass -File scripts\krispy-manifest.ps1 -Version 1.2.3 [-Dist dist]
# -Version is the release tag and BatteryHub's version; -AppVersions (from PowerShell, e.g.
# @{ KrispyTools = '1.1.0' }) gives other apps their own version, which may lag the tag.
# Every app's portable zip (<App>-<version>-portable.zip) and KrispyTools-Setup-<version>.exe must be in -Dist;
# BatteryHub-Setup-<version>.exe is listed too when it is there. The hub trusts nothing in this file on its own: each
# hash must also be in the release's SHA256SUMS.txt signed with the release key.
param(
    [Parameter(Mandatory = $true)][string]$Version,
    [hashtable]$AppVersions = @{},
    [string]$Dist = 'dist',
    [string]$Out,
    [string]$Repository = 'krisgfx9/Wireless-Device-Battery-Monitor'
)
$ErrorActionPreference = 'Stop'
if ($Version -notmatch '^(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)$') { throw 'Version must be MAJOR.MINOR.PATCH, for example 1.2.3.' }
if (-not $Out) { $Out = Join-Path $Dist 'krispy-tools.json' }
$tag = "v$Version"
$base = "https://github.com/$Repository/releases/download/$tag/"

function Get-Asset([string]$Name) {
    $path = Join-Path $Dist $Name
    if (-not (Test-Path -LiteralPath $path)) { throw "$path is missing." }
    $hash = (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash.ToLower()
    $size = (Get-Item -LiteralPath $path).Length
    "`"asset`": `"$Name`", `"url`": `"$base$Name`", `"sha256`": `"$hash`", `"size`": $size"
}

function Get-AppVersion([string]$App) {
    if ($App -eq 'BatteryHub' -or -not $AppVersions.ContainsKey($App)) { return $Version }
    $v = $AppVersions[$App]
    if ($v -notmatch '^(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)$') { throw "-AppVersions: $App must be MAJOR.MINOR.PATCH." }
    $v
}
$names = [ordered]@{ krispytools = 'KrispyTools'; batteryhub = 'BatteryHub'; nowplaying = 'NowPlaying'
                     volumemixer = 'VolumeMixer'; pomodoro = 'Pomodoro'; todo = 'Todo' }
$entries = foreach ($id in $names.Keys) {
    $v = Get-AppVersion $names[$id]
    $asset = if ($id -eq 'krispytools') { "KrispyTools-Setup-$v.exe" } else { "$($names[$id])-$v-portable.zip" }
    $entry = "`"version`": `"$v`", " + (Get-Asset $asset)
    $setup = "BatteryHub-Setup-$Version.exe"
    if ($id -eq 'batteryhub' -and (Test-Path -LiteralPath (Join-Path $Dist $setup))) {
        $entry += ",`n      `"setup`": { " + (Get-Asset $setup) + " }"
    }
    "    `"$id`": {`n      $entry`n    }"
}
$json = "{`n  `"format`": 1,`n  `"tag`": `"$tag`",`n  `"sums`": `"${base}SHA256SUMS.txt`",`n  `"signature`": `"${base}SHA256SUMS.txt.sig`",`n" +
        "  `"apps`": {`n" + ($entries -join ",`n") + "`n  }`n}`n"
[IO.File]::WriteAllText((Resolve-Path -LiteralPath (Split-Path -Parent $Out)).Path + '\' + (Split-Path -Leaf $Out), $json,
    (New-Object Text.UTF8Encoding($false)))
Write-Host "Wrote $Out"
