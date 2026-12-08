<#
.SYNOPSIS
    One-command build & packaging pipeline for the Far Cry 3 P2P Co-op Mod.
    Runs: bootstrap check -> game audit -> unpack patch -> apply overlays -> repack & verify -> package release.
#>
[CmdletBinding()]
param(
    [string]$GameDir = "",
    [switch]$SkipBootstrap
)

$ErrorActionPreference = "Stop"
$Root = $PSScriptRoot
$ToolsDir = Join-Path $Root "tools\dunia2"
$BuildDir = Join-Path $Root "build"
$ModSrcDir = Join-Path $Root "mod_src"
$VendorDir = Join-Path $Root "vendor"
$DistDir = Join-Path $Root "dist\FC3SeamlessCoop"

Write-Host "=== Far Cry 3 P2P Co-op Build Pipeline ===" -ForegroundColor Cyan

# 1. Ensure tools exist
$unpackExe = Join-Path $ToolsDir "Gibbed.Dunia2.Unpack.exe"
$packExe = Join-Path $ToolsDir "Gibbed.Dunia2.Pack.exe"
if (-not $SkipBootstrap -and (-not (Test-Path $unpackExe) -or -not (Test-Path $packExe))) {
    Write-Host "[STEP 1] Running bootstrap.ps1..." -ForegroundColor Yellow
    & (Join-Path $Root "scripts\bootstrap.ps1")
}

# 2. Audit game installation
Write-Host "[STEP 2] Auditing Far Cry 3 installation..." -ForegroundColor Yellow
$manifestPath = Join-Path $BuildDir "game_manifest.json"
$auditArgs = @((Join-Path $Root "scripts\audit_game.py"), "--output", $manifestPath)
if ($GameDir) { $auditArgs += @("--game-dir", $GameDir) }
& python @auditArgs
$manifest = Get-Content $manifestPath -Raw | ConvertFrom-Json

# 3. Prepare release folder structure
New-Item -ItemType Directory -Force -Path $DistDir, (Join-Path $DistDir "mod\data_win32"), (Join-Path $DistDir "mod\bin"), (Join-Path $DistDir "launcher") | Out-Null

# 4. Unpack -> Domino Patch -> Overlay -> Repack -> Verify (when game files are available)
if ($manifest.status -eq "ok" -and $manifest.files.'data_win32/patch.fat'.exists) {
    $backupFat = Join-Path $manifest.game_dir "_fc3_coop_backup\files\data_win32\patch.fat"
    $vanillaFat = if (Test-Path $backupFat) { $backupFat } else { Join-Path $manifest.game_dir "data_win32\patch.fat" }
    $unpackedDir = Join-Path $BuildDir "unpacked_patch"
    $verifyDir = Join-Path $BuildDir "verify_unpack"
    $outFat = Join-Path $DistDir "mod\data_win32\patch.fat"

    Write-Host "[STEP 3] Unpacking vanilla patch.fat ($vanillaFat)..." -ForegroundColor Yellow
    if (Test-Path $unpackedDir) { Remove-Item -Recurse -Force $unpackedDir }
    & $unpackExe -o $vanillaFat $unpackedDir
    if ($LASTEXITCODE -ne 0) { throw "Gibbed.Dunia2.Unpack failed!" }

    # Apply OpenWorldCoop archive overrides FIRST so our Domino patcher can patch enableinitialspawn.lua too
    $owCandidates = @(
        (Join-Path $VendorDir "OpenWorldCoop"),
        (Join-Path $Root "Far Cry 3")
    )
    $owDir = $owCandidates | Where-Object { (Test-Path $_) -and ((Get-ChildItem $_ -Force | Measure-Object).Count -gt 0) } | Select-Object -First 1
    if ($owDir) {
        Write-Host "[STEP 3a] Merging OpenWorldCoop base from $owDir..." -ForegroundColor Yellow
        $owPatchFat = Get-ChildItem -Path $owDir -Recurse -Filter "patch.fat" | Select-Object -First 1
        if ($owPatchFat) {
            $owUnpacked = Join-Path $BuildDir "unpacked_owcoop"
            if (Test-Path $owUnpacked) { Remove-Item -Recurse -Force $owUnpacked }
            & $unpackExe -o $owPatchFat.FullName $owUnpacked
            if ($LASTEXITCODE -eq 0) {
                # Copy OpenWorldCoop files EXCEPT pure free-roam CoopAI_EncounterPawn/CoopVehicle_ sector overrides
                # so vanilla solo-story world sectors stay intact while preserving Co-op spawn/boot/streaming files.
                & python -c "
import pathlib, shutil
src_root = pathlib.Path(r'$owUnpacked')
dst_root = pathlib.Path(r'$unpackedDir')
copied, skipped = 0, 0
for f in src_root.rglob('*'):
    if not f.is_file(): continue
    rel = f.relative_to(src_root)
    if f.suffix.lower() == '.fcb' and 'nomadobjecttemplates' not in f.name.lower() and 'spawnpointslibrary' not in f.name.lower() and 'omnis' not in f.name.lower():
        data = f.read_bytes()
        if b'CoopAI_EncounterPawn' in data or b'CoopVehicle_' in data:
            skipped += 1
            continue
    dst = dst_root / rel
    dst.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(f, dst)
    copied += 1
print(f'[OK] Merged {copied} OpenWorldCoop files (stripped {skipped} free-roam sector overrides to preserve vanilla story sectors).')
"
                if ($LASTEXITCODE -ne 0) { throw "OpenWorldCoop selective merge failed!" }
            }
        }
        # Also bundle OpenWorldCoop's merged fc3_main_vistas.fat / .dat (skip if already identical size)
        $owVistasFat = Get-ChildItem -Path $owDir -Recurse -Filter "fc3_main_vistas.fat" | Select-Object -First 1
        if ($owVistasFat) {
            $vistasDstDir = Join-Path $DistDir "mod\data_win32\worlds\fc3_main"
            New-Item -ItemType Directory -Force -Path $vistasDstDir | Out-Null
            foreach ($ext in @(".fat", ".dat")) {
                $srcV = [System.IO.Path]::ChangeExtension($owVistasFat.FullName, $ext)
                $dstV = Join-Path $vistasDstDir ("fc3_main_vistas" + $ext)
                if ((Test-Path $srcV) -and ((-not (Test-Path $dstV)) -or ((Get-Item $dstV).Length -ne (Get-Item $srcV).Length))) {
                    Write-Host "       Copying $(Split-Path -Leaf $srcV) to dist..." -ForegroundColor DarkCyan
                    Copy-Item -Force $srcV $dstV
                }
            }
        }
    }

    # Merge any user-supplied graphics overhaul / texture / community mods from vendor\UserMods\
    $userModsDir = Join-Path $VendorDir "UserMods"
    if (Test-Path $userModsDir) {
        $userFats = Get-ChildItem -Path $userModsDir -Recurse -Filter "*.fat" -ErrorAction SilentlyContinue
        foreach ($uf in $userFats) {
            Write-Host "[STEP 3b] Merging user graphics/mod archive: $($uf.Name)..." -ForegroundColor Yellow
            $uUnpacked = Join-Path $BuildDir ("unpacked_usermod_" + $uf.BaseName)
            if (Test-Path $uUnpacked) { Remove-Item -Recurse -Force $uUnpacked }
            & $unpackExe -o $uf.FullName $uUnpacked
            if ($LASTEXITCODE -eq 0) {
                Copy-Item -Path (Join-Path $uUnpacked "*") -Destination $unpackedDir -Recurse -Force
            }
        }
        # Also merge loose texture/shader/xml files (ignoring README.txt)
        Get-ChildItem -Path $userModsDir -Directory -ErrorAction SilentlyContinue | ForEach-Object {
            if ($_.Name -notlike "_*") {
                Copy-Item -Path $_.FullName -Destination $unpackedDir -Recurse -Force
            }
        }
    }

    # Stage required vanilla Domino system scripts (WaitingPlayGame, MissionBlock_v2) for FCXCoop campaign fixes
    $fc3MainWork = Join-Path $Root "work\fc3_main"
    if (Test-Path $fc3MainWork) {
        foreach ($relLua in @("domino\system\waitingplaygame.lua", "domino\system\mission_flow\missionblock_v2.lua")) {
            $srcLua = Join-Path $fc3MainWork $relLua
            $dstLua = Join-Path $unpackedDir $relLua
            if ((Test-Path $srcLua) -and (-not (Test-Path $dstLua))) {
                New-Item -ItemType Directory -Force -Path (Split-Path -Parent $dstLua) | Out-Null
                Copy-Item -Force $srcLua $dstLua
            }
        }
    }

    # Run automated Domino Lua Campaign Co-op patcher on the merged tree (patches fc3_master + enableinitialspawn)
    Write-Host "[STEP 3c] Running automated Domino Lua campaign patcher..." -ForegroundColor Yellow
    $dominoStage = Join-Path $BuildDir "domino_stage"
    if (Test-Path $dominoStage) { Remove-Item -Recurse -Force $dominoStage }
    New-Item -ItemType Directory -Force -Path (Join-Path $dominoStage "patch") | Out-Null
    Copy-Item -Path (Join-Path $unpackedDir "*") -Destination (Join-Path $dominoStage "patch") -Recurse -Force
    $dominoOut = Join-Path $ModSrcDir "domino_patched"
    if (Test-Path $dominoOut) { Remove-Item -Recurse -Force $dominoOut }
    & python (Join-Path $Root "tools\domino_patcher.py") --work-dir $dominoStage --out-dir $dominoOut --report (Join-Path $BuildDir "domino_patch_report.json")
    if ($LASTEXITCODE -ne 0) { throw "domino_patcher.py failed!" }

    # Apply our custom Domino patched scripts & FCB playlist overrides LAST so campaign co-op stays intact
    if (Test-Path $dominoOut) {
        Write-Host "[STEP 3d] Applying Domino co-op patched Lua scripts..." -ForegroundColor Yellow
        Copy-Item -Path (Join-Path $dominoOut "*") -Destination $unpackedDir -Recurse -Force
    }

    $fcbOut = Join-Path $ModSrcDir "fcb_patched"
    if ((Test-Path $fcbOut) -and ((Get-ChildItem $fcbOut -Force | Measure-Object).Count -gt 0)) {
        Write-Host "[STEP 3e] Applying solo-start Co-op playlist FCB overrides..." -ForegroundColor Yellow
        Copy-Item -Path (Join-Path $fcbOut "*") -Destination $unpackedDir -Recurse -Force
    }

    # Patch gamemodesconfig.xml for Hybrid Single-Player Campaign Co-op (CPersistenceMgr HostOnly, Jason Brody, no MP loadout UI)
    $gmXml = Join-Path $unpackedDir "engine\gamemodes\gamemodesconfig.xml"
    if (Test-Path $gmXml) {
        Write-Host "[STEP 3f] Patching gamemodesconfig.xml for Single-Player Campaign Co-op services..." -ForegroundColor Yellow
        & python (Join-Path $Root "tools\patch_gamemodes.py") --input $gmXml --output $gmXml
        if ($LASTEXITCODE -ne 0) { throw "patch_gamemodes.py failed!" }
    }

    Write-Host "[STEP 4] Repacking patch.fat / patch.dat..." -ForegroundColor Yellow
    & $packExe $outFat $unpackedDir
    if ($LASTEXITCODE -ne 0) { throw "Gibbed.Dunia2.Pack failed!" }

    Write-Host "[STEP 5] Verifying repacked archive integrity (round-trip unpack)..." -ForegroundColor Yellow
    if (Test-Path $verifyDir) { Remove-Item -Recurse -Force $verifyDir }
    & $unpackExe -o $outFat $verifyDir
    if ($LASTEXITCODE -ne 0) { throw "Verification unpack failed!" }
    $origCount = (Get-ChildItem $unpackedDir -Recurse -File).Count
    $verifyCount = (Get-ChildItem $verifyDir -Recurse -File).Count
    Write-Host "[OK] Archive verified: $verifyCount files packed & re-unpacked (source tree: $origCount files)." -ForegroundColor Green
} else {
    Write-Host "[SKIP] Game files not yet provided — skipping Dunia 2 patch repack." -ForegroundColor DarkYellow
    Write-Host "       Re-run with: .\build.ps1 -GameDir 'C:\Path\To\Far Cry 3'" -ForegroundColor DarkYellow
}

# 4b. Compile native 32-bit x86 dinput8.dll hook core (FC3CampaignCoop)
$nativeSrc = Join-Path $Root "native\fc3_campaign_coop"
if (Test-Path (Join-Path $nativeSrc "CMakeLists.txt")) {
    Write-Host "[STEP 5b] Building native x86 FC3CampaignCoop (dinput8.dll)..." -ForegroundColor Yellow
    $vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
    $cmakeExe = $null
    if (Test-Path $vswhere) {
        $vsPath = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath | Select-Object -First 1
        if ($vsPath) {
            $cand = Join-Path $vsPath "Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe"
            if (Test-Path $cand) { $cmakeExe = $cand }
        }
    }
    if (-not $cmakeExe) {
        $c = Get-Command cmake -ErrorAction SilentlyContinue
        if ($c) { $cmakeExe = $c.Source }
    }
    if (-not $cmakeExe) { throw "CMake not found. Run scripts\setup_re_toolchain.ps1 first." }

    $nativeBuild = Join-Path $BuildDir "native_x86"
    & $cmakeExe -S $nativeSrc -B $nativeBuild -G "Visual Studio 17 2022" -A Win32
    if ($LASTEXITCODE -ne 0) { throw "CMake configure failed for native_x86!" }
    & $cmakeExe --build $nativeBuild --config Release
    if ($LASTEXITCODE -ne 0) { throw "CMake build failed for native_x86!" }

    $builtDll = Join-Path $nativeBuild "bin\Release\dinput8.dll"
    & python (Join-Path $Root "tests\verify_native_dll.py") $builtDll
    if ($LASTEXITCODE -ne 0) { throw "Native dinput8.dll verification failed!" }

    Copy-Item -Force $builtDll (Join-Path $DistDir "mod\bin\dinput8.dll")
    Copy-Item -Force (Join-Path $nativeSrc "fc3_coop.ini.default") (Join-Path $DistDir "mod\bin\fc3_coop.ini")
}

# 5. Bundle bgFC3 vendor overlay if present
$bgDir = Join-Path $VendorDir "bgFC3"
if ((Test-Path $bgDir) -and ((Get-ChildItem $bgDir -Force | Measure-Object).Count -gt 0)) {
    Write-Host "[STEP 6] Bundling vendor/bgFC3 LAN layer..." -ForegroundColor Yellow
    $bgDistDir = Join-Path $DistDir "bgFC3"
    New-Item -ItemType Directory -Force -Path $bgDistDir | Out-Null

    # Copy runtime DLLs into mod/bin/ (flattened) for one-click installation
    $runtimeDlls = @("bgfc3.dll", "bgFC3lms.dll", "upc_r1_loader.dll")
    foreach ($dllName in $runtimeDlls) {
        $foundDll = Get-ChildItem -Path $bgDir -Recurse -Filter $dllName | Select-Object -First 1
        if ($foundDll) {
            Copy-Item -Force $foundDll.FullName (Join-Path $DistDir "mod\bin\$dllName")
        }
    }

    # Copy full bgFC3 folder (skip files already present and locked by a running bgFC3Launcher.exe)
    Get-ChildItem -Path $bgDir -Recurse -File | ForEach-Object {
        $dstFile = Join-Path $bgDistDir $_.Name
        if (-not (Test-Path $dstFile) -or ((Get-Item $dstFile).Length -ne $_.Length)) {
            Copy-Item -Force $_.FullName $dstFile
        }
    }
}

# 6. Bundle launcher, saved config, & one-click entry point
Write-Host "[STEP 7] Packaging one-click P2P launcher..." -ForegroundColor Yellow
Copy-Item -Force (Join-Path $Root "launcher\fc3_coop_launcher.py") (Join-Path $DistDir "launcher\fc3_coop_launcher.py")
Copy-Item -Force (Join-Path $Root "scripts\audit_game.py") (Join-Path $DistDir "launcher\audit_game.py")
Copy-Item -Force (Join-Path $Root "Launch_FC3_Coop.bat") (Join-Path $DistDir "Launch_FC3_Coop.bat")

if ($manifest.status -eq "ok" -and $manifest.game_dir) {
    $cfgJson = @{ game_dir = $manifest.game_dir; detected_version = $manifest.detected_version } | ConvertTo-Json
    Set-Content -Path (Join-Path $Root "launcher\config.json") -Value $cfgJson -Encoding UTF8
    Set-Content -Path (Join-Path $DistDir "launcher\config.json") -Value $cfgJson -Encoding UTF8
}

Write-Host "`n[DONE] Release bundle ready at: $DistDir" -ForegroundColor Green
