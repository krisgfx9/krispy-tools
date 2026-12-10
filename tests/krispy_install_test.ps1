# End-to-end test of the hub's install, update and uninstall against a local release (no GitHub, no real install):
#   powershell -ExecutionPolicy Bypass -File tests\krispy_install_test.ps1
# Needs the six exes built (build.bat). Makes two fake releases (1.0.0 and 1.0.1) of the built exes in a temp
# folder, signs their SHA256SUMS.txt with a throw-away key (KRISPY_TOOLS_TEST_KEY, honoured by development builds
# only), and runs KrispyTools.exe --silent with KRISPY_TOOLS_TEST_ROOT, so everything lands in the temp folder and
# under HKCU\Software\KrispyTools\Test (removed at the end).
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
Import-Module (Join-Path $root 'scripts\release-key.psm1') -Force
$hub = Join-Path $root 'KrispyTools.exe'
foreach ($exe in 'KrispyTools.exe', 'BatteryHub.exe', 'NowPlaying.exe', 'VolumeMixer.exe', 'Pomodoro.exe', 'Todo.exe') {
    if (-not (Test-Path (Join-Path $root $exe))) { throw "Build $exe first (build.bat)." }
}
$work = Join-Path ([IO.Path]::GetTempPath()) ("krispy-install-test-" + [guid]::NewGuid().ToString('N').Substring(0, 8))
New-Item -ItemType Directory $work | Out-Null
$testKey = 'HKCU:\Software\KrispyTools\Test'
$failures = 0
function Check([bool]$ok, [string]$what) {
    if ($ok) { Write-Host "  ok   $what" } else { Write-Host "  FAIL $what" -ForegroundColor Red; $script:failures++ }
}

# A throw-away release key: the hub (a development build) accepts it through KRISPY_TOOLS_TEST_KEY.
$key = [Security.Cryptography.CngKey]::Create([Security.Cryptography.CngAlgorithm]::ECDsaP256, [NullString]::Value,
    (New-Object Security.Cryptography.CngKeyCreationParameters -Property @{ ExportPolicy = 'AllowPlaintextExport' }))
$ecdsa = New-Object Security.Cryptography.ECDsaCng($key)
$ecdsa.HashAlgorithm = [Security.Cryptography.CngAlgorithm]::Sha256

function New-Release([string]$Version, [string]$Folder) {
    New-Item -ItemType Directory $Folder | Out-Null
    $stage = Join-Path $Folder 'stage'
    foreach ($app in 'BatteryHub', 'NowPlaying', 'VolumeMixer', 'Pomodoro', 'Todo') {
        Remove-Item $stage -Recurse -Force -ErrorAction SilentlyContinue
        New-Item -ItemType Directory $stage | Out-Null
        Copy-Item (Join-Path $root "$app.exe") $stage
        Copy-Item (Join-Path $root 'LICENSE') (Join-Path $stage 'LICENSE.txt')
        if ($app -eq 'BatteryHub') { Set-Content (Join-Path $stage 'extra.txt') "release $Version" }
        Compress-Archive -Path "$stage\*" -DestinationPath (Join-Path $Folder "$app-$Version-portable.zip")
    }
    Remove-Item $stage -Recurse -Force
    Copy-Item $hub (Join-Path $Folder "KrispyTools-Setup-$Version.exe")  # stands in for the setup; never run here
    & (Join-Path $root 'scripts\krispy-manifest.ps1') -Version $Version -Dist $Folder | Out-Null
    $sums = foreach ($f in Get-ChildItem $Folder -File | Where-Object { $_.Name -ne 'krispy-tools.json' }) {
        "$((Get-FileHash $f.FullName -Algorithm SHA256).Hash.ToLower())  $($f.Name)"
    }
    $bytes = (New-Object Text.UTF8Encoding($false)).GetBytes(($sums -join "`n") + "`n")
    [IO.File]::WriteAllBytes((Join-Path $Folder 'SHA256SUMS.txt'), $bytes)
    [IO.File]::WriteAllText((Join-Path $Folder 'SHA256SUMS.txt.sig'), [Convert]::ToBase64String($ecdsa.SignData($bytes)) + "`n")
}

function Hub([string[]]$Arguments) {
    # Not Start-Process -Wait: that also waits for the apps the hub starts again after an update.
    $quoted = (@('--silent', '--no-start') + $Arguments | ForEach-Object { '"' + $_ + '"' }) -join ' '
    $p = [Diagnostics.Process]::Start($hub, $quoted)
    if (-not $p.WaitForExit(120000)) { $p.Kill(); return -1 }
    return $p.ExitCode
}

try {
    $env:KRISPY_TOOLS_TEST_ROOT = Join-Path $work 'root'
    $env:KRISPY_TOOLS_TEST_KEY = Get-PublicKeyText $key
    New-Release '1.0.0' (Join-Path $work 'r100')
    New-Release '1.0.1' (Join-Path $work 'r101')
    $m100 = Join-Path $work 'r100\krispy-tools.json'
    $m101 = Join-Path $work 'r101\krispy-tools.json'
    $programs = Join-Path $env:KRISPY_TOOLS_TEST_ROOT 'Programs'

    Write-Host 'Manifest'
    $json = Get-Content $m100 -Raw | ConvertFrom-Json
    Check ($json.format -eq 1 -and $json.tag -eq 'v1.0.0' -and $json.apps.batteryhub.asset -eq 'BatteryHub-1.0.0-portable.zip') 'krispy-manifest.ps1 output'
    Check ((Hub @('--manifest', $m100)) -eq 0) 'reads a valid manifest'

    Write-Host 'Install'
    Check ((Hub @('--manifest', $m100, '--install', 'all')) -eq 0) '--install all exits 0'
    foreach ($id in 'batteryhub', 'nowplaying', 'volumemixer', 'pomodoro', 'todo') {
        $exe = @{ batteryhub = 'BatteryHub.exe'; nowplaying = 'NowPlaying.exe'; volumemixer = 'VolumeMixer.exe'; pomodoro = 'Pomodoro.exe'; todo = 'Todo.exe' }[$id]
        Check (Test-Path (Join-Path $programs "$id\$exe")) "$id installed under the test root"
        $k = Get-ItemProperty "$testKey\Apps\$id" -ErrorAction SilentlyContinue
        Check ($k -and $k.Version -eq '1.0.0' -and $k.InstallDir -eq (Join-Path $programs $id)) "$id install key"
    }
    Check ((Get-Content (Join-Path $programs 'batteryhub\extra.txt')) -eq 'release 1.0.0') 'zip files extracted'
    Check (-not (Test-Path 'HKCU:\Software\KrispyTools\Apps\nowplaying') -or
           (Get-ItemProperty 'HKCU:\Software\KrispyTools\Apps\nowplaying').InstallDir -notlike "$work*") 'real install key untouched'

    Write-Host 'Update (running app is closed and started again)'
    $mixer = Join-Path $programs 'volumemixer\VolumeMixer.exe'
    $running = Start-Process $mixer -PassThru
    Start-Sleep -Milliseconds 800
    $wasUp = -not $running.HasExited
    Check ((Hub @('--manifest', $m101, '--update-all')) -eq 0) '--update-all exits 0'
    foreach ($id in 'batteryhub', 'nowplaying', 'volumemixer', 'pomodoro', 'todo') {
        Check ((Get-ItemProperty "$testKey\Apps\$id").Version -eq '1.0.1') "$id updated to 1.0.1"
    }
    Check ((Get-Content (Join-Path $programs 'batteryhub\extra.txt')) -eq 'release 1.0.1') 'files replaced'
    Check (-not (Get-ChildItem $programs -Recurse -Filter '*.krispy-old')) 'no .krispy-old files left'
    if ($wasUp) {
        Check ($running.HasExited) 'old Volume Mixer closed for the update'
        $again = Get-Process VolumeMixer -ErrorAction SilentlyContinue | Where-Object { $_.Path -eq $mixer }
        Check ([bool]$again) 'Volume Mixer started again after the update'
        $again | Stop-Process -Force -ErrorAction SilentlyContinue
    } else { Write-Host '  skip Volume Mixer exited on its own (another instance runs?)' }
    Check ((Hub @('--manifest', $m101, '--install', 'nowplaying')) -eq 0) 'installing a current app is a no-op'

    Write-Host 'Signature and integrity'
    $bad = Join-Path $work 'bad'
    Copy-Item (Join-Path $work 'r101') $bad -Recurse
    Remove-Item "$testKey\Apps\nowplaying" -Recurse
    Remove-Item (Join-Path $programs 'nowplaying') -Recurse
    $zip = Join-Path $bad 'NowPlaying-1.0.1-portable.zip'
    $b = [IO.File]::ReadAllBytes($zip); $b[100] = $b[100] -bxor 1; [IO.File]::WriteAllBytes($zip, $b)
    Check ((Hub @('--manifest', (Join-Path $bad 'krispy-tools.json'), '--install', 'nowplaying')) -eq 1) 'a changed zip is refused'
    Check (-not (Test-Path (Join-Path $programs 'nowplaying'))) 'nothing installed from it'
    Copy-Item (Join-Path $work 'r101\NowPlaying-1.0.1-portable.zip') $zip -Force
    $sig = Join-Path $bad 'SHA256SUMS.txt.sig'
    $s = [Convert]::FromBase64String((Get-Content $sig -Raw).Trim()); $s[5] = $s[5] -bxor 1
    [IO.File]::WriteAllText($sig, [Convert]::ToBase64String($s) + "`n")
    Check ((Hub @('--manifest', (Join-Path $bad 'krispy-tools.json'), '--install', 'nowplaying')) -eq 1) 'a bad signature is refused'
    $env:KRISPY_TOOLS_TEST_KEY = ''
    Check ((Hub @('--manifest', $m101, '--install', 'nowplaying')) -eq 1) 'files signed by an unknown key are refused'
    $env:KRISPY_TOOLS_TEST_KEY = Get-PublicKeyText $key
    Check ((Hub @('--manifest', $m101, '--install', 'nowplaying')) -eq 0) 'the good release installs again'

    Write-Host 'Uninstall'
    New-Item -Force "$testKey\Run" | Out-Null
    Set-ItemProperty "$testKey\Run" KrispyNowPlaying ('"' + (Join-Path $programs 'nowplaying\NowPlaying.exe') + '"')
    Set-Content (Join-Path $programs 'nowplaying\user-file.txt') 'not ours'
    Check ((Hub @('--uninstall', 'nowplaying,volumemixer')) -eq 0) '--uninstall exits 0'
    Check (-not (Test-Path (Join-Path $programs 'nowplaying\NowPlaying.exe'))) 'files removed'
    Check (Test-Path (Join-Path $programs 'nowplaying\user-file.txt')) 'files the hub did not install are kept'
    Check (-not (Test-Path (Join-Path $programs 'volumemixer'))) 'empty folder removed'
    Check (-not (Test-Path "$testKey\Apps\nowplaying")) 'install key removed'
    Check ($null -eq (Get-ItemProperty "$testKey\Run" -ErrorAction SilentlyContinue).KrispyNowPlaying) 'Run value removed'
    Check ((Hub @('--install', 'nosuchapp')) -eq 1) 'unknown id rejected'
} finally {
    Get-Process BatteryHub, NowPlaying, VolumeMixer, Pomodoro, Todo -ErrorAction SilentlyContinue | Where-Object { $_.Path -like "$work*" } |
        Stop-Process -Force -ErrorAction SilentlyContinue
    Remove-Item $testKey -Recurse -Force -ErrorAction SilentlyContinue
    Remove-Item $work -Recurse -Force -ErrorAction SilentlyContinue
    $key.Dispose()
}
if ($failures) { Write-Host "$failures check(s) failed." -ForegroundColor Red; exit 1 }
Write-Host 'Krispy Tools install tests passed (manifest, install, update with restart, signature, uninstall).'
