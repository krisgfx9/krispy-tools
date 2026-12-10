# Writes a languages file (every lang\*.txt joined, each after an "@file <name>" line) that keeps only the phrases an
# app's sources contain, so a small app does not carry (and parse into memory) every other app's translations.
#   filter-languages.ps1 -Out build\nowplaying_languages.txt -Sources apps\nowplaying\src,shared\taskbar.cpp
#   filter-languages.ps1 -In build\languages.txt -Out build\volumemixer_languages.txt -Sources apps\volumemixer\src
# -In is an already joined file (build\languages.txt); without it lang\*.txt are joined here.
# Every L"..." literal in the .cpp / .h files under -Sources counts as a phrase (a superset of what T() / TF() get).
# Kept: "@file" / "@code" / "@name" / "@rtl" lines and the lines whose English text is one of those phrases.
param(
    [string]$In = '',
    [Parameter(Mandatory = $true)][string]$Out,
    [Parameter(Mandatory = $true)][string]$Sources  # comma-separated (-File passes one string)
)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
function Resolve([string]$p) { if ([IO.Path]::IsPathRooted($p)) { $p } else { Join-Path $root $p } }

function Unescape([string]$s) {  # the same rule as shared/i18n.cpp's Unescape: "\n" is a line break, "\x" is x
    $sb = New-Object System.Text.StringBuilder
    for ($i = 0; $i -lt $s.Length; $i++) {
        $c = $s[$i]
        if ($c -eq '\' -and $i + 1 -lt $s.Length) {
            $i++
            $n = $s[$i]
            if ($n -eq 'n') { [void]$sb.Append("`n") } elseif ($n -eq 't') { [void]$sb.Append("`t") } else { [void]$sb.Append($n) }
        } else {
            [void]$sb.Append($c)
        }
    }
    $sb.ToString()
}

$phrases = New-Object 'System.Collections.Generic.HashSet[string]'
$literal = [regex]'L"((?:[^"\\\r\n]|\\.)*)"'
foreach ($src in ($Sources -split ',' | ForEach-Object { $_.Trim() } | Where-Object { $_ })) {
    $path = Resolve $src
    $files = if (Test-Path $path -PathType Container) { Get-ChildItem $path -Recurse -Include *.cpp, *.h } else { Get-Item $path }
    foreach ($f in $files) {
        $text = [IO.File]::ReadAllText($f.FullName, [Text.Encoding]::UTF8)
        foreach ($m in $literal.Matches($text)) { [void]$phrases.Add((Unescape $m.Groups[1].Value)) }
    }
}

if ($In) {
    $lines = [IO.File]::ReadAllLines((Resolve $In), [Text.Encoding]::UTF8)
} else {
    $lines = New-Object System.Collections.Generic.List[string]
    foreach ($file in Get-ChildItem -LiteralPath (Join-Path $root 'lang') -Filter '*.txt' | Sort-Object Name) {
        $lines.Add("@file $($file.BaseName)")
        $lines.AddRange([IO.File]::ReadAllLines($file.FullName, [Text.Encoding]::UTF8))
        $lines.Add('')
    }
}

$keep = New-Object System.Collections.Generic.List[string]
foreach ($line in $lines) {
    $t = $line.Trim().TrimStart([char]0xFEFF)
    if ($t.StartsWith('@')) { $keep.Add($t); continue }
    if ($t.Length -eq 0 -or $t.StartsWith('#')) { continue }
    $eq = $t.IndexOf(' = ')
    if ($eq -lt 0 -and $t.EndsWith(' =')) { $eq = $t.Length - 2 }  # "Phrase =": untranslated (the template)
    if ($eq -lt 0) { continue }
    if ($phrases.Contains((Unescape $t.Substring(0, $eq).Trim()))) { $keep.Add($line) }
}
$outPath = Resolve $Out
New-Item -ItemType Directory -Force (Split-Path $outPath -Parent) | Out-Null
$content = ($keep -join "`n") + "`n"
$utf8 = New-Object System.Text.UTF8Encoding($false)
if (-not (Test-Path -LiteralPath $outPath) -or [IO.File]::ReadAllText($outPath, $utf8) -ne $content) {
    [IO.File]::WriteAllText($outPath, $content, $utf8)  # unchanged content keeps its timestamp (no needless rebuild)
}
