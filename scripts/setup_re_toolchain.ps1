param(
    [switch]$InstallGhidra
)

$ErrorActionPreference = "Stop"
$RepoRoot = Split-Path -Parent $PSScriptRoot

Write-Host "=== Far Cry 3 Campaign Co-op Toolchain Audit & Setup ===" -ForegroundColor Cyan

# 1. Locate MSVC 2022 x86 Build Tools & CMake via vswhere
$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vsPath = $null
if (Test-Path $vswhere) {
    $vsPath = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath | Select-Object -First 1
}

if (-not $vsPath) {
    Write-Host "[!] Visual Studio C++ x86/x64 Build Tools not found. Installing via winget..." -ForegroundColor Yellow
    winget install --id Microsoft.VisualStudio.2022.BuildTools --accept-package-agreements --accept-source-agreements --override "--quiet --wait --norestart --add Microsoft.VisualStudio.Workload.VCTools --includeRecommended"
    $vsPath = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath | Select-Object -First 1
}

if (-not $vsPath) {
    throw "MSVC Build Tools installation could not be located."
}

$vcvars32 = Join-Path $vsPath "VC\Auxiliary\Build\vcvars32.bat"
$cmakeExe = Join-Path $vsPath "Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe"
if (-not (Test-Path $cmakeExe)) {
    $c = Get-Command cmake -ErrorAction SilentlyContinue
    if ($c) { $cmakeExe = $c.Source }
}

Write-Host "[OK] VS Path  : $vsPath" -ForegroundColor Green
Write-Host "[OK] vcvars32 : $vcvars32" -ForegroundColor Green
Write-Host "[OK] CMake    : $cmakeExe" -ForegroundColor Green

# 2. Verify Python RE / Lua packages
Write-Host "Checking Python packages (frida-tools, luaparser, pefile)..." -ForegroundColor Cyan
python -c "import frida, luaparser, pefile; print('[OK] frida', frida.__version__, '| pefile', pefile.__version__)"
if ($LASTEXITCODE -ne 0) {
    python -m pip install --upgrade frida-tools luaparser pefile
}

# 3. Optional portable Ghidra setup
if ($InstallGhidra) {
    $ghidraDir = Join-Path $RepoRoot "tools\ghidra"
    if (-not (Test-Path (Join-Path $ghidraDir "support\analyzeHeadless.bat"))) {
        Write-Host "Checking Java for Ghidra..." -ForegroundColor Cyan
        java -version
        Write-Host "Downloading latest Ghidra release metadata from GitHub..." -ForegroundColor Cyan
        $rel = Invoke-RestMethod -Uri "https://api.github.com/repos/NationalSecurityAgency/ghidra/releases/latest" -Headers @{"User-Agent"="FC3CoopSetup"}
        $asset = $rel.assets | Where-Object { $_.name -like "*.zip" } | Select-Object -First 1
        if (-not $asset) { throw "Could not find Ghidra zip asset." }
        $zipPath = Join-Path $RepoRoot "tools\$($asset.name)"
        New-Item -ItemType Directory -Force -Path (Join-Path $RepoRoot "tools") | Out-Null
        Invoke-WebRequest -Uri $asset.browser_download_url -OutFile $zipPath
        Expand-Archive -Path $zipPath -DestinationPath (Join-Path $RepoRoot "tools") -Force
        $extracted = Get-ChildItem -Path (Join-Path $RepoRoot "tools") -Directory -Filter "ghidra_*" | Select-Object -First 1
        if ($extracted) {
            if (Test-Path $ghidraDir) { Remove-Item -Recurse -Force $ghidraDir }
            Move-Item $extracted.FullName $ghidraDir
        }
        Remove-Item $zipPath -Force -ErrorAction SilentlyContinue
    }
    Write-Host "[OK] Ghidra ready at $ghidraDir" -ForegroundColor Green
}

Write-Host "=== Toolchain Ready ===" -ForegroundColor Green
