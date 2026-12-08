<#
.SYNOPSIS
    Automated bootstrap script for the Far Cry 3 P2P Co-op Mod workspace.
    Clones public reference repositories, builds Gibbed.Dunia2 tools, and checks vendor packages.
#>
[CmdletBinding()]
param(
    [switch]$SkipClone,
    [switch]$SkipBuildTools
)

$ErrorActionPreference = "Stop"
$Root = Split-Path -Parent $PSScriptRoot
$RefsDir = Join-Path $Root "refs"
$ToolsDir = Join-Path $Root "tools\dunia2"
$VendorDir = Join-Path $Root "vendor"

Write-Host "=== Far Cry 3 P2P Co-op Bootstrap ===" -ForegroundColor Cyan
Write-Host "Workspace root: $Root"

New-Item -ItemType Directory -Force -Path $RefsDir, $ToolsDir, $VendorDir, (Join-Path $Root "build"), (Join-Path $Root "mod_src"), (Join-Path $Root "dist") | Out-Null

# 1. Check prerequisites
foreach ($cmd in @("git", "python", "dotnet")) {
    if (-not (Get-Command $cmd -ErrorAction SilentlyContinue)) {
        throw "Required tool '$cmd' not found on PATH. Please install it and re-run bootstrap.ps1."
    }
}

# 2. Clone public reference repositories
if (-not $SkipClone) {
    $repos = @(
        @{ Name = "Gibbed.Dunia2"; Url = "https://github.com/gibbed/Gibbed.Dunia2.git" },
        @{ Name = "FarCry3Coop";   Url = "https://github.com/Bantila/FarCry3Coop.git" },
        @{ Name = "far_cry_3";     Url = "https://github.com/lstrsrt/far_cry_3.git" }
    )

    foreach ($repo in $repos) {
        $target = Join-Path $RefsDir $repo.Name
        if (Test-Path (Join-Path $target ".git")) {
            Write-Host "[OK] $($repo.Name) already cloned at $target" -ForegroundColor Green
        } else {
            Write-Host "[CLONE] Cloning $($repo.Url) -> $target ..." -ForegroundColor Yellow
            git clone --depth 1 $repo.Url $target
            if ($LASTEXITCODE -ne 0) {
                throw "Failed to clone $($repo.Url)"
            }
        }
    }
}

# 3. Build Gibbed.Dunia2 Unpack, Pack & ConvertBinaryObject tools
if (-not $SkipBuildTools) {
    $duniaDir = Join-Path $RefsDir "Gibbed.Dunia2"

    # Gibbed.Dunia2 originally referenced these via SVN externals; clone them in-place if missing
    $duniaDeps = @(
        @{ Name = "Gibbed.IO";          Url = "https://github.com/gibbed/Gibbed.IO.git" },
        @{ Name = "Gibbed.ProjectData"; Url = "https://github.com/gibbed/Gibbed.ProjectData.git" },
        @{ Name = "NDesk.Options";      Url = "https://github.com/gibbed/NDesk.Options.git" }
    )
    foreach ($dep in $duniaDeps) {
        $depTarget = Join-Path $duniaDir $dep.Name
        if (-not (Test-Path (Join-Path $depTarget "$($dep.Name).csproj"))) {
            Write-Host "[CLONE] Cloning Gibbed dependency $($dep.Name) ..." -ForegroundColor Yellow
            if (Test-Path $depTarget) { Remove-Item -Recurse -Force $depTarget }
            git clone --depth 1 $dep.Url $depTarget
            if ($LASTEXITCODE -ne 0) { throw "Failed to clone $($dep.Url)" }
        }
    }

    $wrapperDir = Join-Path $Root "tools\dunia2_build"
    $projects = @(
        "Gibbed.Dunia2.Unpack.csproj",
        "Gibbed.Dunia2.Pack.csproj"
    )

    Write-Host "[BUILD] Building Gibbed.Dunia2 tools via .NET SDK wrappers..." -ForegroundColor Yellow
    $allOk = $true
    foreach ($projName in $projects) {
        $proj = Join-Path $wrapperDir $projName
        if (Test-Path $proj) {
            dotnet build $proj -c Release -o $ToolsDir --nologo -v minimal
            if ($LASTEXITCODE -ne 0) { $allOk = $false }
        }
    }
    $projData = Join-Path $duniaDir "bin\projects"
    if (Test-Path $projData) {
        Copy-Item -Recurse -Force $projData (Join-Path $ToolsDir "projects")
    }
    foreach ($lzoDll in @("lzo_32.dll", "lzo_64.dll")) {
        $lzoSrc = Join-Path $duniaDir "Gibbed.Dunia2.FileFormats\$lzoDll"
        if (Test-Path $lzoSrc) {
            Copy-Item -Force $lzoSrc (Join-Path $ToolsDir $lzoDll)
        }
    }
    if ($allOk) {
        Write-Host "[OK] Gibbed.Dunia2 tools built into $ToolsDir" -ForegroundColor Green
    } else {
        Write-Warning "One or more Gibbed.Dunia2 projects failed to build."
    }
}

# 4. Check vendor packages (manual downloads due to upstream distribution)
Write-Host "`n=== Vendor Package Status ($VendorDir) ===" -ForegroundColor Cyan
$bgfc3Dir = Join-Path $VendorDir "bgFC3"
$owCoopDir = Join-Path $VendorDir "OpenWorldCoop"
New-Item -ItemType Directory -Force -Path $bgfc3Dir, $owCoopDir | Out-Null

if ((Get-ChildItem -Path $bgfc3Dir -Force | Measure-Object).Count -gt 0) {
    Write-Host "[OK] bgFC3 files detected in $bgfc3Dir" -ForegroundColor Green
} else {
    Write-Host "[OPTIONAL/RECOMMENDED] Place bgFC3 (from https://bgamer.dev/downloads) into: $bgfc3Dir" -ForegroundColor DarkYellow
}

if ((Get-ChildItem -Path $owCoopDir -Force | Measure-Object).Count -gt 0) {
    Write-Host "[OK] Open World Co-op Mod files detected in $owCoopDir" -ForegroundColor Green
} else {
    Write-Host "[OPTIONAL/RECOMMENDED] Place Open World Co-op Mod (Nexus Mods #220) into: $owCoopDir" -ForegroundColor DarkYellow
}

Write-Host "`nBootstrap complete." -ForegroundColor Cyan
