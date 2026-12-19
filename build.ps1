<#
.SYNOPSIS
  Desperados: Wanted Dead or Alive - static recompilation, start to finish, on Windows 10/11.

.DESCRIPTION
  1. Checks what the build needs and says how to get anything missing
     (-InstallMissing gets it with winget and pip).
  2. Finds your game: -GameDir, else the GOG or Steam install, else the GOG
     installer in cd\ (unpacked with innoextract, never run).
  3. Recompiles desperados.exe to C and builds the 32-bit host:
     rebase -> catalog -> lift -> build. A stage whose inputs have not
     changed since its last run is skipped (-Force redoes them all).
  4. Checks the new exe: it maps the game and binds every import.
  5. Replaces the game's desperados.exe with the recompiled one. The original
     is kept beside it as desperados.original.exe; -Restore puts it back.

  Nothing of the game is downloaded or uploaded: the C is made from your copy
  and stays on this machine.

.EXAMPLE
  .\build.ps1 -CheckOnly
.EXAMPLE
  .\build.ps1                                   # find the game, build, install
.EXAMPLE
  .\build.ps1 -GameDir "C:\GOG Games\Desperados - Wanted Dead or Alive"
.EXAMPLE
  .\build.ps1 -NoInstall                        # build only
.EXAMPLE
  .\build.ps1 -Restore -GameDir "C:\GOG Games\Desperados - Wanted Dead or Alive"
#>
[CmdletBinding()]
param(
    [string]$GameDir,             # the folder with desperados.exe
    [string]$Installer,           # a GOG setup_desperados_*.exe to unpack instead
    [switch]$CheckOnly,           # the requirements, nothing else
    [switch]$InstallMissing,      # winget/pip what is missing
    [switch]$NoInstall,           # build, do not touch the game folder
    [switch]$Restore,             # put the original exe back
    [switch]$Force,               # redo every stage
    [switch]$AllowUnknownExe,     # build from an exe that is not the known GOG 1.0.2 one
    [ValidateSet('RelWithDebInfo', 'Release', 'Debug')]
    [string]$BuildType = 'RelWithDebInfo'
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version 2.0

$Root    = Split-Path -Parent $MyInvocation.MyCommand.Path
$Proj    = Join-Path $Root 'desperados-recomp'
$Work    = Join-Path $Proj 'work'
$Logs    = Join-Path $Work 'logs'
$BuildDir = Join-Path $Proj 'build'
$HostExe = Join-Path $BuildDir 'desperados.exe'

$ExeName   = 'desperados.exe'
$OrigName  = 'desperados.original.exe'
$ImageName = 'desperados.recomp.img'
$Manifest  = 'desperados.recomp.json'
$KnownSha  = '30ca9b806318a3fee99b28529bd502f4a87b5699b7bc5f3422ffd6b0d9221b06'   # GOG 1.0.2 (22409)
$GogId     = '1207658926'
$SteamId   = '260730'
$MinFreeGB = 4

# ---------------------------------------------------------------- output ----
function Step($t)  { Write-Host ''; Write-Host "== $t" -ForegroundColor Cyan }
function Ok($t)    { Write-Host "  [ ok ] $t" -ForegroundColor Green }
function Warn($t)  { Write-Host "  [warn] $t" -ForegroundColor Yellow }
function Bad($t)   { Write-Host "  [MISS] $t" -ForegroundColor Red }
function Info($t)  { Write-Host "         $t" -ForegroundColor DarkGray }
function Die($t)   { Write-Host ''; Write-Host "error: $t" -ForegroundColor Red; exit 1 }

function Sha256($path) { (Get-FileHash -Algorithm SHA256 -LiteralPath $path).Hash.ToLower() }

# -------------------------------------------------------- the game folder ----
function Test-GameDir($d) {
    return $d -and (Test-Path -LiteralPath (Join-Path $d $ExeName)) -and (Test-Path -LiteralPath (Join-Path $d 'data'))
}

function Find-GogGame {
    foreach ($k in @("HKLM:\SOFTWARE\WOW6432Node\GOG.com\Games\$GogId", "HKLM:\SOFTWARE\GOG.com\Games\$GogId")) {
        try { $p = (Get-ItemProperty -LiteralPath $k -ErrorAction Stop).path; if (Test-GameDir $p) { return $p } } catch {}
    }
    return $null
}

function Find-SteamGame {
    $steam = $null
    foreach ($k in @('HKCU:\Software\Valve\Steam', 'HKLM:\SOFTWARE\WOW6432Node\Valve\Steam')) {
        try {
            $item = Get-ItemProperty -LiteralPath $k -ErrorAction Stop
            foreach ($n in @('SteamPath', 'InstallPath')) {
                if ($item.PSObject.Properties[$n]) { $steam = $item.$n; break }
            }
            if ($steam) { break }
        } catch {}
    }
    if (-not $steam) { return $null }
    $libs = @($steam)
    $vdf = Join-Path $steam 'steamapps\libraryfolders.vdf'
    if (Test-Path -LiteralPath $vdf) {
        foreach ($m in [regex]::Matches((Get-Content -Raw -LiteralPath $vdf), '"path"\s+"([^"]+)"')) {
            $libs += $m.Groups[1].Value -replace '\\\\', '\'
        }
    }
    foreach ($lib in $libs) {
        $acf = Join-Path $lib "steamapps\appmanifest_$SteamId.acf"
        if (Test-Path -LiteralPath $acf) {
            $m = [regex]::Match((Get-Content -Raw -LiteralPath $acf), '"installdir"\s+"([^"]+)"')
            if ($m.Success) {
                $p = Join-Path $lib ("steamapps\common\" + $m.Groups[1].Value)
                if (Test-GameDir $p) { return $p }
            }
        }
    }
    return $null
}

function Resolve-GameDir {
    if ($GameDir) {
        $d = (Resolve-Path -LiteralPath $GameDir -ErrorAction SilentlyContinue)
        if (-not $d -or -not (Test-GameDir $d.Path)) { Die "$GameDir has no $ExeName and data\ folder" }
        return $d.Path
    }
    $g = Find-GogGame;   if ($g) { Info "GOG install: $g";   return $g }
    $s = Find-SteamGame; if ($s) { Info "Steam install: $s"; return $s }
    $x = Join-Path $Root 'extract\gog'
    if (Test-GameDir $x) { Info "unpacked installer: $x"; return $x }
    return $null
}

# ------------------------------------------------------------ the tools ----
$script:Py = $null
$script:VS = $null
$script:Missing = @()

# A native program, its stderr not an error: Windows PowerShell 5.1 turns
# stderr output into a terminating error under -ErrorAction Stop.
function Invoke-Quiet([scriptblock]$cmd) {
    $old = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    try { & $cmd 2>$null } finally { $ErrorActionPreference = $old }
}

function Find-Python {
    foreach ($c in @(@('py', '-3'), @('python'), @('python3'))) {
        $exe = Get-Command $c[0] -ErrorAction SilentlyContinue
        if (-not $exe) { continue }
        # the Microsoft Store's python.exe stub prints nothing useful
        if ($exe.Source -like '*\WindowsApps\*') { continue }
        $pre = @($c | Select-Object -Skip 1)
        # no quotes inside: 5.1 drops them on the way to a native program
        $v = Invoke-Quiet { & $exe.Source @pre -c 'import sys;print(sys.version.split()[0])' }
        if ($LASTEXITCODE -eq 0 -and $v) {
            return @{ Exe = $exe.Source; Args = $pre; Version = [version](($v | Select-Object -First 1).Trim() -replace '[^0-9.].*$', '') }
        }
    }
    return $null
}

function Invoke-Py {
    param([Parameter(ValueFromRemainingArguments = $true)] $Rest)
    & $script:Py.Exe @($script:Py.Args + $Rest)
}

function Find-VS {
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    if (-not (Test-Path -LiteralPath $vswhere)) { return $null }
    $p = Invoke-Quiet { & $vswhere -latest -products * -version '[16.0,)' `
           -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath }
    if ($p) {
        $p = @($p)[0]
        $ver = Invoke-Quiet { & $vswhere -latest -products * -version '[16.0,)' `
                 -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property catalog_productDisplayVersion }
        return @{ Path = $p; Version = @($ver)[0] }
    }
    return $null
}

function Need($what, $fix, $winget) {
    Bad $what
    Info "fix: $fix"
    $script:Missing += @{ What = $what; Winget = $winget }
}

function Test-Requirements($game) {
    Step 'Requirements'
    $script:Missing = @()

    # Windows 10/11, 64-bit
    $os = [Environment]::OSVersion.Version
    $caption = (Get-CimInstance Win32_OperatingSystem -ErrorAction SilentlyContinue).Caption
    if ($os.Major -ge 10 -and [Environment]::Is64BitOperatingSystem) { Ok "$caption ($os), 64-bit" }
    else { Need "Windows 10 or 11, 64-bit (found $os)" 'this build runs on 64-bit Windows 10/11 only' $null }

    # disk
    $drive = (Get-Item -LiteralPath $Root).PSDrive
    $free = [math]::Round($drive.Free / 1GB, 1)
    if ($free -ge $MinFreeGB) { Ok "$free GB free on $($drive.Name):" }
    else { Need "$MinFreeGB GB free on $($drive.Name): for the generated C and the build (have $free GB)" 'free some space' $null }

    # Python 3.10+ with pefile and capstone
    $script:Py = Find-Python
    if (-not $script:Py) {
        Need 'Python 3.10+' 'winget install Python.Python.3.12  (then open a new terminal)' 'Python.Python.3.12'
    } elseif ($script:Py.Version -lt [version]'3.10') {
        Need "Python 3.10+ (found $($script:Py.Version))" 'winget install Python.Python.3.12' 'Python.Python.3.12'
    } else {
        Ok "Python $($script:Py.Version) ($($script:Py.Exe))"
        foreach ($mod in @('pefile', 'capstone')) {
            Invoke-Quiet { Invoke-Py -c "import $mod" } | Out-Null
            if ($LASTEXITCODE -eq 0) { Ok "Python module $mod" }
            else { Need "Python module $mod" "$($script:Py.Exe) $($script:Py.Args -join ' ') -m pip install --user pefile capstone" "pip:$mod" }
        }
    }

    # Visual Studio 2019/2022 (or Build Tools) with the C++ x86/x64 tools, CMake, Ninja
    $script:VS = Find-VS
    if (-not $script:VS) {
        Need 'Visual Studio 2022 (or its Build Tools) with "Desktop development with C++"' `
             'winget install Microsoft.VisualStudio.2022.BuildTools --override "--passive --wait --add Microsoft.VisualStudio.Workload.VCTools --includeRecommended"' `
             'vs'
    } else {
        Ok "Visual Studio $($script:VS.Version) C++ tools ($($script:VS.Path))"
        $cm = Join-Path $script:VS.Path 'Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe'
        $nj = Join-Path $script:VS.Path 'Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja\ninja.exe'
        if ((Test-Path $cm) -or (Get-Command cmake -ErrorAction SilentlyContinue)) { Ok 'CMake' }
        else { Need 'CMake 3.20+' 'add the "C++ CMake tools for Windows" component, or: winget install Kitware.CMake' 'Kitware.CMake' }
        if ((Test-Path $nj) -or (Get-Command ninja -ErrorAction SilentlyContinue)) { Ok 'Ninja' }
        else { Need 'Ninja' 'add the "C++ CMake tools for Windows" component, or: winget install Ninja-build.Ninja' 'Ninja-build.Ninja' }
    }

    # The VC++ 2013 x86 runtime: the game imports msvcr120/msvcp120 (32-bit)
    $sys32 = Join-Path $env:WINDIR 'SysWOW64'
    $crtInGame = $game -and (Test-Path -LiteralPath (Join-Path $game 'msvcr120.dll'))
    if ((Test-Path (Join-Path $sys32 'msvcr120.dll')) -and (Test-Path (Join-Path $sys32 'msvcp120.dll')) -or $crtInGame) {
        Ok 'Visual C++ 2013 runtime (x86)'
    } else {
        Need 'Visual C++ 2013 runtime (x86), which the game itself needs' 'winget install Microsoft.VCRedist.2013.x86' 'Microsoft.VCRedist.2013.x86'
    }

    # the game
    if (-not $game) {
        $inst = Get-Installer
        if ($inst) {
            $ie = Get-Command innoextract -ErrorAction SilentlyContinue
            if ($ie) { Ok "GOG installer $(Split-Path -Leaf $inst) (will be unpacked with innoextract)" }
            else { Need 'innoextract, to unpack the GOG installer' 'winget install dscharrer.innoextract' 'dscharrer.innoextract' }
        } else {
            Need 'the game: no GOG or Steam install found, no installer in cd\' `
                 'pass -GameDir "<folder with desperados.exe>", or put setup_desperados_*.exe in cd\' $null
        }
    } else {
        $exe = Join-Path $game $ExeName
        $orig = Join-Path $game $OrigName
        $src = $exe
        if (Test-Path -LiteralPath $orig) { $src = $orig; Info 'the recompiled exe is installed; reading the original beside it' }
        $h = Sha256 $src
        if ($h -eq $KnownSha) { Ok "$ExeName is the known GOG 1.0.2 build ($game)" }
        elseif ($AllowUnknownExe) { Warn "$ExeName is not the known build (sha256 $h); -AllowUnknownExe given" }
        else {
            Need "$ExeName is not the known GOG 1.0.2 (22409) build (sha256 $h)" `
                 'this project was made with that build; -AllowUnknownExe tries anyway (addresses may differ)' $null
        }
    }

    if ($script:Missing.Count) {
        Write-Host ''
        Write-Host "  $($script:Missing.Count) requirement(s) missing." -ForegroundColor Red
        return $false
    }
    Write-Host ''
    Write-Host '  everything needed is here.' -ForegroundColor Green
    return $true
}

function Install-Missing {
    Step 'Installing what is missing'
    $winget = Get-Command winget -ErrorAction SilentlyContinue
    foreach ($m in $script:Missing) {
        $id = $m.Winget
        if (-not $id) { Warn "cannot install by itself: $($m.What)"; continue }
        if ($id -like 'pip:*') {
            Info "pip install $($id.Substring(4))"
            Invoke-Py -m pip install --user $id.Substring(4)
        } elseif (-not $winget) {
            Warn "winget is not available; install by hand: $($m.What)"
        } elseif ($id -eq 'vs') {
            Info 'Visual Studio 2022 Build Tools with the C++ workload (several GB, takes a while)'
            winget install --id Microsoft.VisualStudio.2022.BuildTools -e --accept-package-agreements --accept-source-agreements `
                --override '--passive --wait --add Microsoft.VisualStudio.Workload.VCTools --includeRecommended'
        } else {
            Info "winget install $id"
            winget install --id $id -e --accept-package-agreements --accept-source-agreements
        }
    }
    # a fresh PATH for what winget just added
    $env:Path = [Environment]::GetEnvironmentVariable('Path', 'Machine') + ';' + [Environment]::GetEnvironmentVariable('Path', 'User')
}

function Get-Installer {
    if ($Installer) { return (Resolve-Path -LiteralPath $Installer).Path }
    $c = Get-ChildItem -LiteralPath (Join-Path $Root 'cd') -Filter 'setup_desperados_*.exe' -ErrorAction SilentlyContinue |
         Select-Object -First 1
    if ($c) { return $c.FullName }
    return $null
}

function Expand-Installer {
    $inst = Get-Installer
    $out = Join-Path $Root 'extract\gog'
    Step "Unpacking $(Split-Path -Leaf $inst)"
    New-Item -ItemType Directory -Force (Join-Path $Root 'extract') | Out-Null
    Invoke-Logged (Join-Path $Root 'extract\innoextract.log') { innoextract --language en-US -d $out $inst }
    if ($LASTEXITCODE -ne 0) { Die 'innoextract failed; see extract\innoextract.log' }
    Ok "unpacked to $out"
    return $out
}

# ------------------------------------------------------------ the stages ----
# A stage is skipped when a stamp file holds the same key as now: the hashes
# of its inputs. The keys chain (each stage's key includes the one before),
# so a new exe or a new toolkit redoes everything after it.
function Get-TreeKey($paths) {
    $sb = New-Object System.Text.StringBuilder
    foreach ($p in $paths) {
        if (Test-Path -LiteralPath $p -PathType Container) {
            Get-ChildItem -LiteralPath $p -Recurse -File -Include *.py, *.c, *.h, *.cmake, *.json, *.txt, *.cmd |
                Where-Object { $_.FullName -notmatch '\\(__pycache__|build|work|gen)\\' } |
                Sort-Object FullName | ForEach-Object { [void]$sb.Append($_.FullName.Substring($Root.Length)).Append((Sha256 $_.FullName)) }
        } elseif (Test-Path -LiteralPath $p) {
            [void]$sb.Append($p.Substring($Root.Length)).Append((Sha256 $p))
        }
    }
    $bytes = [Text.Encoding]::UTF8.GetBytes($sb.ToString())
    $sha = [Security.Cryptography.SHA256]::Create()
    return ([BitConverter]::ToString($sha.ComputeHash($bytes)) -replace '-', '').ToLower()
}

function Invoke-Stage($name, $key, $outputs, [scriptblock]$body) {
    $stamp = Join-Path $Work "$name.stamp"
    $have = $true
    foreach ($o in $outputs) { if (-not (Test-Path -LiteralPath $o)) { $have = $false } }
    if (-not $Force -and $have -and (Test-Path -LiteralPath $stamp) -and ((Get-Content -Raw -LiteralPath $stamp).Trim() -eq $key)) {
        Ok "$name : up to date, skipped"
        return
    }
    $log = Join-Path $Logs "$name.log"
    Info "$name ... (log: $log)"
    $t = [Diagnostics.Stopwatch]::StartNew()
    & $body $log
    if ($LASTEXITCODE -ne 0) {
        Get-Content -LiteralPath $log -Tail 25 -ErrorAction SilentlyContinue | ForEach-Object { Info $_ }
        Die "$name failed (exit $LASTEXITCODE); the whole log is $log"
    }
    foreach ($o in $outputs) { if (-not (Test-Path -LiteralPath $o)) { Die "$name made no $o; see $log" } }
    Set-Content -LiteralPath $stamp -Value $key -Encoding ASCII
    Ok ("$name : done in {0:n0} s" -f $t.Elapsed.TotalSeconds)
}

function Invoke-Logged($log, [scriptblock]$cmd) {
    # Python and MSVC write progress to stderr: both streams go to the log,
    # and the exit code is the tool's, not PowerShell's.
    $old = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    try { & $cmd *>&1 | ForEach-Object { "$_" } | Out-File -LiteralPath $log -Encoding utf8 }
    finally { $ErrorActionPreference = $old }
}

function Build-All($game) {
    Step 'Recompiling'
    New-Item -ItemType Directory -Force $Logs | Out-Null
    $env:DESPERADOS_GAME = $game
    $env:PCRECOMP = Join-Path $Root 'pcrecomp'
    $src = Join-Path $game $ExeName
    if (Test-Path -LiteralPath (Join-Path $game $OrigName)) { $src = Join-Path $game $OrigName }

    $toolkit = Get-TreeKey @((Join-Path $Root 'pcrecomp\tools'))
    $kRebase  = Get-TreeKey @($src, (Join-Path $Proj 'tools\rebase.py'))
    $kCatalog = $kRebase + (Get-TreeKey @((Join-Path $Proj 'tools\catalog.py'), (Join-Path $Proj 'tools\seeds'))) + $toolkit
    $kLift    = $kCatalog + (Get-TreeKey @((Join-Path $Proj 'run_lift.py')))
    $kBuild   = $kLift + (Get-TreeKey @((Join-Path $Proj 'src\runtime'), (Join-Path $Proj 'CMakeLists.txt'),
                                        (Join-Path $Root 'pcrecomp\runtime'), (Join-Path $Root 'pcrecomp\cmake'))) + $BuildType

    Push-Location $Proj
    try {
        Invoke-Stage 'rebase' $kRebase @((Join-Path $Work "rebased\$ExeName")) {
            param($log) Invoke-Logged $log { Invoke-Py tools\rebase.py }
        }
        Invoke-Stage 'catalog' $kCatalog @((Join-Path $Work "$ExeName.functions.json")) {
            param($log) Invoke-Logged $log { Invoke-Py tools\catalog.py --force }
        }
        Invoke-Stage 'lift' $kLift @((Join-Path $Proj 'src\recomp\gen\recomp_dispatch.c')) {
            param($log) Invoke-Logged $log { Invoke-Py run_lift.py }
        }
        Invoke-Stage 'resources' $kRebase @((Join-Path $Work 'desperados.rc')) {
            param($log) Invoke-Logged $log { Invoke-Py tools\resources.py }
        }
        Invoke-Stage 'build' $kBuild @($HostExe) {
            param($log)
            $env:BUILD_TYPE = $BuildType
            # a new build type or toolchain needs a fresh configure
            $cache = Join-Path $BuildDir 'CMakeCache.txt'
            if ((Test-Path $cache) -and -not (Select-String -LiteralPath $cache -SimpleMatch "CMAKE_BUILD_TYPE:STRING=$BuildType" -Quiet)) {
                Remove-Item -LiteralPath $cache
                Remove-Item -LiteralPath (Join-Path $BuildDir 'build.ninja') -ErrorAction SilentlyContinue
            }
            Invoke-Logged $log { cmd /c (Join-Path $Proj 'build.cmd') }
        }
    } finally { Pop-Location }
    $lift = Get-Content -Raw (Join-Path $Work 'lift_stats.json') | ConvertFrom-Json
    $s = $lift.$ExeName
    Info ("lifted {0} functions, {1} lift errors, {2} files; host {3:n0} MB" -f $s.lifted, $s.errors, $s.files, ((Get-Item $HostExe).Length / 1MB))
}

function Test-Host($game) {
    Step 'Checking the new exe'
    $img = Join-Path $Work "rebased\$ExeName"
    $old = $ErrorActionPreference; $ErrorActionPreference = 'Continue'
    $out = & $HostExe --dry-run --game $game --rebased (Split-Path $img) 2>&1 | ForEach-Object { "$_" }
    $ErrorActionPreference = $old
    $code = $LASTEXITCODE
    $out | Where-Object { $_ -match 'mapped|imports|dispatch' } | ForEach-Object { Info $_.Trim() }
    if ($code -ne 0) { $out | ForEach-Object { Info $_ }; Die 'the recompiled exe did not map and bind the game (see above)' }
    Ok 'maps the game and binds every import'
}

# ------------------------------------------------------- install, restore ----
function Assert-NotRunning($game) {
    $exe = (Join-Path $game $ExeName).ToLower()
    $p = Get-Process -Name desperados -ErrorAction SilentlyContinue | Where-Object { $_.Path -and $_.Path.ToLower() -eq $exe }
    if ($p) { Die 'Desperados is running from that folder; quit it first' }
}

function Assert-Writable($game) {
    $probe = Join-Path $game ".recomp-write-test-$PID"
    try { [IO.File]::WriteAllText($probe, 'x'); Remove-Item -LiteralPath $probe }
    catch { Die "cannot write to $game. Run this from a terminal opened as administrator (Program Files needs it)." }
}

function Install-Recomp($game) {
    Step "Installing into $game"
    Assert-NotRunning $game
    Assert-Writable $game
    $exe  = Join-Path $game $ExeName
    $orig = Join-Path $game $OrigName
    if (-not (Test-Path -LiteralPath $orig)) {
        $h = Sha256 $exe
        if ($h -ne $KnownSha -and -not $AllowUnknownExe) { Die "$exe is not the original GOG exe (sha256 $h); not replacing it" }
        Move-Item -LiteralPath $exe -Destination $orig
        Ok "original kept as $OrigName"
    } else {
        Ok "original already kept as $OrigName"
    }
    Copy-Item -LiteralPath $HostExe -Destination $exe -Force
    Copy-Item -LiteralPath (Join-Path $Work "rebased\$ExeName") -Destination (Join-Path $game $ImageName) -Force
    $pdb = [IO.Path]::ChangeExtension($HostExe, '.pdb')
    if (Test-Path -LiteralPath $pdb) { Copy-Item -LiteralPath $pdb -Destination (Join-Path $game 'desperados.pdb') -Force }
    [ordered]@{
        installed    = (Get-Date).ToString('s')
        original     = $OrigName
        original_sha = Sha256 $orig
        recomp_sha   = Sha256 $exe
        image        = $ImageName
        build_type   = $BuildType
        source       = $Root
    } | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $game $Manifest) -Encoding UTF8
    Ok "$ExeName is now the recompiled game (with $ImageName beside it)"
    Info "start it as before (GOG Galaxy, the shortcut, or $exe)."
    Info "the game's options still work: desperados.exe NOSMOOTHMOUSE MOUSEFACTOR 0.5"
    Info "undo: .\build.ps1 -Restore -GameDir `"$game`""
}

function Restore-Original($game) {
    Step "Restoring the original exe in $game"
    $orig = Join-Path $game $OrigName
    if (-not (Test-Path -LiteralPath $orig)) { Ok 'nothing to restore: no desperados.original.exe there'; return }
    Assert-NotRunning $game
    Assert-Writable $game
    Move-Item -LiteralPath $orig -Destination (Join-Path $game $ExeName) -Force
    foreach ($f in @($ImageName, $Manifest, 'desperados.pdb', 'desperados_recomp.log', 'desperados_crash.log')) {
        Remove-Item -LiteralPath (Join-Path $game $f) -ErrorAction SilentlyContinue
    }
    $h = Sha256 (Join-Path $game $ExeName)
    if ($h -eq $KnownSha) { Ok 'the original desperados.exe is back (checksum matches)' }
    else { Ok "desperados.exe put back (sha256 $h)" }
}

# ------------------------------------------------------------------ main ----
Write-Host 'Desperados: Wanted Dead or Alive - static recompilation for Windows' -ForegroundColor White

if ($Restore) {
    $g = Resolve-GameDir
    if (-not $g) { Die 'no game folder found; pass -GameDir' }
    Restore-Original $g
    exit 0
}

$game = Resolve-GameDir
$ready = Test-Requirements $game
if (-not $ready -and $InstallMissing) {
    Install-Missing
    $ready = Test-Requirements $game
}
if ($CheckOnly) { if ($ready) { exit 0 } else { exit 1 } }
if (-not $ready) { Die 'requirements missing (above). -InstallMissing gets what winget and pip can.' }

if (-not $game) { $game = Expand-Installer }
Build-All $game
Test-Host $game
if ($NoInstall) {
    Write-Host ''
    Ok "built $HostExe (not installed: -NoInstall)"
    Info "run it in place:  $HostExe --run --game `"$game`""
    exit 0
}
Install-Recomp $game
