# Writes build\languages-krispytools.txt: the built-in languages (lang\*.txt) cut down to the phrases the hub uses,
# so KrispyTools.exe stays small (all of lang\ is ~470 KB). Same format as build\languages.txt (see shared\i18n.cpp):
# each file after an "@file <name>" line. The phrases are every T(L"...") / TF(L"...") in apps\krispytools\src.
param([string]$Out = 'build\languages-krispytools.txt')
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$phrases = New-Object 'System.Collections.Generic.HashSet[string]'
foreach ($file in Get-ChildItem (Join-Path $root 'apps\krispytools\src') -Filter *.cpp) {
    $text = [IO.File]::ReadAllText($file.FullName)
    foreach ($m in [regex]::Matches($text, 'TF?\(L"((?:[^"\\]|\\.)*)"')) {
        [void]$phrases.Add(($m.Groups[1].Value -replace '\\"', '"' -replace '\\\\', '\'))
    }
}
$sb = New-Object Text.StringBuilder
foreach ($file in Get-ChildItem (Join-Path $root 'lang') -Filter *.txt | Sort-Object Name) {
    if ($file.BaseName.StartsWith('_')) { continue }
    [void]$sb.Append("@file $($file.BaseName)`n")
    foreach ($line in [IO.File]::ReadAllLines($file.FullName, [Text.Encoding]::UTF8)) {
        $eq = $line.IndexOf(' = ')
        if ($line.StartsWith('@') -or ($eq -gt 0 -and $phrases.Contains($line.Substring(0, $eq).Trim()))) {
            [void]$sb.Append($line).Append("`n")
        }
    }
}
$path = Join-Path $root $Out
New-Item -ItemType Directory -Force (Split-Path $path) | Out-Null
$new = $sb.ToString()
# Unchanged output keeps its time stamp, so make does not rebuild the resource for nothing.
if (-not (Test-Path $path) -or [IO.File]::ReadAllText($path) -ne $new) {
    [IO.File]::WriteAllText($path, $new, (New-Object Text.UTF8Encoding($false)))
}
