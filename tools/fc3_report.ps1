<#
.SYNOPSIS
    Unified Far Cry 3 diagnostic, crash collector, and 4 GB Large Address Aware tool.
.DESCRIPTION
    Collects system/GPU/pagefile specs, 4 GB (LAA) status on farcry3.exe & farcry3_d3d11.exe,
    live 32-bit loaded module map (automatically querying via 32-bit PowerShell if Far Cry 3 is open),
    Windows Event Log crashes (Application 1000/1001 and System 26 popups), file SHA-256 hashes,
    backup manifest state, save file inventory, and native/Lua mod logs into one report file.
    Optionally applies (-Apply4GB) or restores (-Restore4GB) the 4 GB LAA flag with .before4gb backups.
#>
param(
    [string]$GameDir = "",
    [string]$OutFile = "",
    [switch]$Apply4GB,
    [switch]$Restore4GB,
    [switch]$NoPrompt
)

$ErrorActionPreference = "Continue"

function Test-Fc3GameDir([string]$Candidate) {
    if ([string]::IsNullOrWhiteSpace($Candidate)) { return $false }
    $p = $Candidate.Trim('" ')
    return (Test-Path -LiteralPath (Join-Path $p "bin\FC3.dll")) -and
           (Test-Path -LiteralPath (Join-Path $p "data_win32\patch.fat"))
}

function Find-Fc3GameDir {
    if (Test-Fc3GameDir $GameDir) { return (Resolve-Path -LiteralPath $GameDir.Trim('" ')).Path }

    $candidates = @(
        (Join-Path $PSScriptRoot "..\AnkerGames\Games\Far Cry 3-671\Far Cry 3"),
        (Join-Path $PSScriptRoot ".."),
        "C:\Program Files (x86)\Steam\steamapps\common\Far Cry 3",
        "C:\Program Files (x86)\Ubisoft\Ubisoft Game Launcher\games\Far Cry 3",
        "D:\SteamLibrary\steamapps\common\Far Cry 3",
        "E:\SteamLibrary\steamapps\common\Far Cry 3"
    )
    foreach ($cfgPath in @(
        (Join-Path $PSScriptRoot "config.json"),
        (Join-Path $PSScriptRoot "..\launcher\config.json")
    )) {
        if (Test-Path -LiteralPath $cfgPath) {
            try {
                $cfg = Get-Content -LiteralPath $cfgPath -Raw | ConvertFrom-Json
                if ($cfg.game_dir) { $candidates = @($cfg.game_dir) + $candidates }
            } catch {}
        }
    }
    foreach ($c in $candidates) {
        if (Test-Fc3GameDir $c) { return (Resolve-Path -LiteralPath $c).Path }
    }
    if (-not $NoPrompt) {
        $entered = (Read-Host "Paste your Far Cry 3 game folder (contains bin and data_win32)").Trim('" ')
        if (Test-Fc3GameDir $entered) { return (Resolve-Path -LiteralPath $entered).Path }
        if (Test-Fc3GameDir (Split-Path -Parent $entered)) {
            return (Resolve-Path -LiteralPath (Split-Path -Parent $entered)).Path
        }
        return $entered
    }
    return ""
}

function Get-PeInfo([string]$ExePath) {
    if (-not (Test-Path -LiteralPath $ExePath)) {
        return [PSCustomObject]@{ Exists = $false; ValidPe = $false; Laa = $false; Characteristics = 0 }
    }
    $bytes = [IO.File]::ReadAllBytes($ExePath)
    if ($bytes.Length -lt 0x100 -or $bytes[0] -ne 0x4D -or $bytes[1] -ne 0x5A) {
        return [PSCustomObject]@{ Exists = $true; ValidPe = $false; Laa = $false; Characteristics = 0 }
    }
    $pe = [BitConverter]::ToInt32($bytes, 0x3C)
    if ($pe -lt 0 -or ($pe + 24) -gt $bytes.Length -or $bytes[$pe] -ne 0x50 -or $bytes[$pe + 1] -ne 0x45) {
        return [PSCustomObject]@{ Exists = $true; ValidPe = $false; Laa = $false; Characteristics = 0 }
    }
    $chars = [BitConverter]::ToUInt16($bytes, $pe + 22)
    return [PSCustomObject]@{
        Exists = $true
        ValidPe = $true
        Laa = (($chars -band 0x0020) -ne 0)
        Characteristics = $chars
        PeOffset = $pe
    }
}

function Set-ExeLaa([string]$ExePath, [bool]$Enable) {
    $info = Get-PeInfo $ExePath
    $name = Split-Path -Leaf $ExePath
    if (-not $info.Exists) { return "$name : missing" }
    $backup = "$ExePath.before4gb"

    if (-not $Enable) {
        if (Test-Path -LiteralPath $backup) {
            Copy-Item -LiteralPath $backup -Destination $ExePath -Force
            return "$name : restored original from $name.before4gb"
        }
        return "$name : no .before4gb backup present (current LAA=$($info.Laa))"
    }

    if (-not $info.ValidPe) { return "$name : invalid PE header, untouched" }
    if ($info.Laa) { return "$name : 4 GB (LAA) already enabled" }
    if (-not (Test-Path -LiteralPath $backup)) {
        Copy-Item -LiteralPath $ExePath -Destination $backup -ErrorAction Stop
    }
    $bytes = [IO.File]::ReadAllBytes($ExePath)
    $flagOffset = $info.PeOffset + 22
    $bytes[$flagOffset] = $bytes[$flagOffset] -bor 0x20
    $tmp = "$ExePath.laa_tmp"
    [IO.File]::WriteAllBytes($tmp, $bytes)
    Move-Item -LiteralPath $tmp -Destination $ExePath -Force
    return "$name : enabled 4 GB (LAA); original backed up as $name.before4gb"
}

$resolvedGame = Find-Fc3GameDir
if (-not $OutFile) {
    $desktop = [Environment]::GetFolderPath("Desktop")
    if (-not $desktop) { $desktop = $PWD.Path }
    $OutFile = Join-Path $desktop "fc3_report.txt"
}

$lines = New-Object System.Collections.Generic.List[string]
$lines.Add("=== Far Cry 3 Co-op Unified Diagnostic Report ===")
$lines.Add("Timestamp   : $(Get-Date -Format 'yyyy-MM-dd HH:mm:ss zzz')")
$lines.Add("OS 64-bit   : $([Environment]::Is64BitOperatingSystem) (PS 64-bit: $([Environment]::Is64BitProcess))")
$lines.Add("Game folder : $resolvedGame")

# Running game check
$runningProcs = @(Get-Process -Name "farcry3*" -ErrorAction SilentlyContinue)
$lines.Add("Game running: $(if ($runningProcs.Count -gt 0) { ($runningProcs | ForEach-Object { "$($_.ProcessName) (PID $($_.Id))" }) -join ', ' } else { 'no' })")

# Optional 4 GB patch / restore
if ($Apply4GB -or $Restore4GB) {
    $lines.Add("")
    $lines.Add("--- 4 GB (Large Address Aware) Action ---")
    if ($runningProcs.Count -gt 0) {
        $msg = "ABORTED: Close Far Cry 3 before changing the 4 GB flag."
        Write-Host $msg -ForegroundColor Red
        $lines.Add($msg)
    } elseif (-not (Test-Fc3GameDir $resolvedGame)) {
        $msg = "ABORTED: Valid Far Cry 3 folder not found: $resolvedGame"
        Write-Host $msg -ForegroundColor Red
        $lines.Add($msg)
    } else {
        foreach ($exeName in @("farcry3.exe", "farcry3_d3d11.exe")) {
            $res = Set-ExeLaa (Join-Path $resolvedGame "bin\$exeName") ([bool]$Apply4GB)
            Write-Host $res -ForegroundColor Cyan
            $lines.Add($res)
        }
    }
}

# Hardware, GPU, RAM, Pagefile
$lines.Add("")
$lines.Add("--- System, GPU & Memory ---")
try {
    $os = Get-CimInstance Win32_OperatingSystem -ErrorAction Stop
    $lines.Add(("OS          : {0} ({1}) | TotalVisibleRAM={2:N0} MB | FreePhysical={3:N0} MB" -f $os.Caption, $os.Version, ($os.TotalVisibleMemorySize / 1024), ($os.FreePhysicalMemory / 1024)))
} catch {}
try {
    Get-CimInstance Win32_PageFileUsage -ErrorAction Stop | ForEach-Object {
        $lines.Add(("PageFile    : {0} | Allocated={1} MB | CurrentUsage={2} MB | Peak={3} MB" -f $_.Name, $_.AllocatedBaseSize, $_.CurrentUsage, $_.PeakUsage))
    }
} catch {}
try {
    Get-CimInstance Win32_VideoController -ErrorAction Stop | ForEach-Object {
        $vramMb = if ($_.AdapterRAM) { [math]::Round($_.AdapterRAM / 1MB, 0) } else { 0 }
        $lines.Add(("GPU         : {0} | Driver={1} | AdapterRAM={2} MB" -f $_.Name, $_.DriverVersion, $vramMb))
    }
} catch {}

# Game binaries, LAA status, SHA-256 hashes
$lines.Add("")
$lines.Add("--- Binaries, 4 GB Flag & Archive Hashes ---")
if ($resolvedGame -and (Test-Path -LiteralPath $resolvedGame)) {
    foreach ($exeName in @("farcry3.exe", "farcry3_d3d11.exe")) {
        $ep = Join-Path $resolvedGame "bin\$exeName"
        $info = Get-PeInfo $ep
        $bak = Test-Path -LiteralPath "$ep.before4gb"
        if ($info.Exists) {
            $lines.Add(("{0,-20} LAA(4GB)={1,-5} Characteristics=0x{2:X4} .before4gb={3}" -f $exeName, $info.Laa, $info.Characteristics, $bak))
        } else {
            $lines.Add("$exeName : missing")
        }
    }

    $hashTargets = @(
        "bin\farcry3.exe",
        "bin\farcry3_d3d11.exe",
        "bin\FC3.dll",
        "bin\FC3_d3d11.dll",
        "bin\dinput8.dll",
        "data_win32\patch.fat",
        "data_win32\patch.dat",
        "_fc3_coop_backup\files\data_win32\patch.fat"
    )
    foreach ($rel in $hashTargets) {
        $fp = Join-Path $resolvedGame $rel
        if (Test-Path -LiteralPath $fp) {
            $item = Get-Item -LiteralPath $fp
            $hash = (Get-FileHash -LiteralPath $fp -Algorithm SHA256).Hash
            $lines.Add(("{0,-48} {1,12} B  SHA256={2}" -f $rel, $item.Length, $hash))
        } else {
            $lines.Add(("{0,-48} (not present)" -f $rel))
        }
    }

    $lines.Add("")
    $lines.Add("--- bin Folder Executables, DLLs & Config ---")
    Get-ChildItem -LiteralPath (Join-Path $resolvedGame "bin") -File -ErrorAction SilentlyContinue |
        Where-Object { $_.Extension -in @('.exe', '.dll', '.asi', '.ini') -or $_.Name -like 'fc3_*' } |
        Sort-Object Name |
        ForEach-Object {
            $lines.Add(("{0,-34} {1,12} B  {2:yyyy-MM-dd HH:mm:ss}" -f $_.Name, $_.Length, $_.LastWriteTime))
        }

    $lines.Add("")
    $lines.Add("--- Save Files Inventory ---")
    $saveFiles = @(Get-ChildItem -Path (Join-Path $resolvedGame "bin") -Filter "*.save" -Recurse -ErrorAction SilentlyContinue)
    if ($saveFiles.Count -eq 0) {
        $lines.Add("No *.save files found under bin.")
    } else {
        foreach ($sf in $saveFiles) {
            $relSave = $sf.FullName.Substring($resolvedGame.Length).TrimStart('\')
            $lines.Add(("{0,-56} {1,10} B  {2:yyyy-MM-dd HH:mm:ss}" -f $relSave, $sf.Length, $sf.LastWriteTime))
        }
    }
} else {
    $lines.Add("Game folder not found or not specified.")
}

# If Far Cry 3 is currently open (e.g. paused at an error box), capture 32-bit module map via Wow64 PowerShell
if ($runningProcs.Count -gt 0) {
    $lines.Add("")
    $lines.Add("--- Live 32-bit Process Module Map ---")
    $ps32 = Join-Path $env:WINDIR "SysWOW64\WindowsPowerShell\v1.0\powershell.exe"
    $modCmd = 'Get-Process farcry3* -ErrorAction SilentlyContinue | Select-Object -First 1 | ForEach-Object { foreach ($m in $_.Modules) { "0x{0:X8} 0x{1:X8} {2} ({3})" -f $m.BaseAddress.ToInt64(), $m.ModuleMemorySize, $m.ModuleName, $m.FileName } }'
    try {
        if ([Environment]::Is64BitProcess -and (Test-Path -LiteralPath $ps32)) {
            $modOut = & $ps32 -NoProfile -ExecutionPolicy Bypass -Command $modCmd 2>$null
            foreach ($row in $modOut) { $lines.Add([string]$row) }
        } else {
            $modOut = Invoke-Expression $modCmd
            foreach ($row in $modOut) { $lines.Add([string]$row) }
        }
    } catch {
        $lines.Add("Could not enumerate 32-bit modules: $_")
    }
}

# Windows Event Logs: Application 1000/1001 + System 26 error popups (last 3 days)
$lines.Add("")
$lines.Add("--- Windows Event Log: Application Crashes (ID 1000/1001, last 3 days) ---")
$since = (Get-Date).AddDays(-3)
$appEvents = @(Get-WinEvent -FilterHashtable @{LogName='Application'; Id=@(1000,1001); StartTime=$since} -ErrorAction SilentlyContinue |
    Where-Object { $_.Message -match 'farcry3|FC3\.dll|FC3_d3d11\.dll' } |
    Select-Object -First 12)
if ($appEvents.Count -eq 0) {
    $lines.Add("None recorded.")
} else {
    foreach ($ev in $appEvents) {
        $lines.Add("[$($ev.TimeCreated.ToString('yyyy-MM-dd HH:mm:ss'))] ID=$($ev.Id)")
        foreach ($ml in ($ev.Message -split "`r?`n")) { $lines.Add("  $ml") }
    }
}

$lines.Add("")
$lines.Add("--- Windows Event Log: System Error Popups (ID 26, last 3 days) ---")
$sysEvents = @(Get-WinEvent -FilterHashtable @{LogName='System'; Id=26; StartTime=$since} -ErrorAction SilentlyContinue |
    Where-Object { $_.Message -match 'farcry3' } |
    Select-Object -First 15)
if ($sysEvents.Count -eq 0) {
    $lines.Add("None recorded.")
} else {
    foreach ($ev in $sysEvents) {
        $lines.Add("[$($ev.TimeCreated.ToString('yyyy-MM-dd HH:mm:ss'))] $($ev.Message -replace '\r?\n', ' | ')")
    }
}

# Native crash log, native coop log, and Lua puppet log
$logCandidates = @()
if ($resolvedGame) {
    $logCandidates += @(
        (Join-Path $resolvedGame "bin\fc3_coop_crash.log"),
        (Join-Path $resolvedGame "bin\fc3_coop.log"),
        (Join-Path $resolvedGame "bin\fc3_coop.ini"),
        (Join-Path $resolvedGame "bin\fc3_puppet.log")
    )
}
if ($env:LOCALAPPDATA) {
    $logCandidates += (Join-Path $env:LOCALAPPDATA "FC3SeamlessCoop\fc3_campaign_coop.log")
}

foreach ($lp in $logCandidates) {
    $lines.Add("")
    $lines.Add("--- Log / Config: $lp (last 80 lines) ---")
    if (Test-Path -LiteralPath $lp) {
        Get-Content -LiteralPath $lp -Tail 80 -ErrorAction SilentlyContinue | ForEach-Object { $lines.Add($_) }
    } else {
        $lines.Add("(not present)")
    }
}

$outDir = Split-Path -Parent $OutFile
if ($outDir -and -not (Test-Path -LiteralPath $outDir)) {
    New-Item -ItemType Directory -Force -Path $outDir | Out-Null
}
$lines | Set-Content -LiteralPath $OutFile -Encoding UTF8
Write-Host "Saved report to: $OutFile" -ForegroundColor Green
