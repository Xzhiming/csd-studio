# Build a runnable Windows folder (CSDStudio.exe + Qt DLLs/plugins) and a zip.
#
#   .\scripts\package_windows.ps1
#   .\scripts\package_windows.ps1 -SkipBuild
#   .\scripts\package_windows.ps1 -QtBin "C:\Qt\6.8.3\msvc2022_64\bin"
#
# Requires CMake, Ninja, Qt 6 (MSVC x64) and zlib (vcpkg). The executable must
# already be built unless -SkipBuild is given.
param(
    [string]$BuildDir = "",
    [string]$QtBin = "",
    [switch]$SkipBuild
)

$ErrorActionPreference = "Stop"

$Root = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
if (-not $BuildDir) { $BuildDir = Join-Path $Root "build" }

$cmakeText = Get-Content (Join-Path $Root "CMakeLists.txt") -Raw
if ($cmakeText -notmatch 'project\(CSDStudio VERSION ([0-9A-Za-z._-]+)') {
    throw "cannot read project version from CMakeLists.txt"
}
$Version = $Matches[1]

$Arch = switch ($env:PROCESSOR_ARCHITECTURE) {
    "AMD64" { "x64" }
    "ARM64" { "arm64" }
    "x86"   { "x86" }
    default { "x64" }
}

if (-not $SkipBuild) {
    Write-Host "==> Building CSD Studio $Version ($Arch)"
    cmake -S $Root -B $BuildDir -G Ninja -DCMAKE_BUILD_TYPE=Release
    if ($LASTEXITCODE -ne 0) { throw "cmake configure failed" }
    cmake --build $BuildDir --target CSDStudio csd2csb310_helper --parallel
    if ($LASTEXITCODE -ne 0) { throw "build failed" }
}

$Exe = @(
    (Join-Path $BuildDir "CSDStudio.exe"),
    (Join-Path $BuildDir "Release\CSDStudio.exe")
) | Where-Object { Test-Path $_ } | Select-Object -First 1
if (-not $Exe) {
    throw "CSDStudio.exe not found under $BuildDir (build it first or drop -SkipBuild)"
}

$WinDeployQt = if ($QtBin) {
    $candidate = Join-Path $QtBin "windeployqt.exe"
    if (Test-Path $candidate) { $candidate } else { $null }
} else {
    (Get-Command windeployqt.exe -ErrorAction SilentlyContinue).Source
}
if (-not $WinDeployQt) {
    throw "windeployqt.exe not found. Pass -QtBin <Qt bin directory> or add Qt to PATH."
}

$DistRoot = Join-Path $Root "dist"
$Dist = Join-Path $DistRoot "CSDStudio-$Version-Windows-$Arch"
$Zip = "$Dist.zip"

Write-Host "==> Assembling $Dist"
if (Test-Path $Dist) { Remove-Item $Dist -Recurse -Force }
if (Test-Path $Zip) { Remove-Item $Zip -Force }
New-Item -ItemType Directory -Path $Dist | Out-Null
Copy-Item $Exe (Join-Path $Dist "CSDStudio.exe")
# 3.10 export helper (plain C++ binary, no Qt runtime deps). Placed next to the
# exe so CsbExport resolves it via QCoreApplication::applicationDirPath().
$Helper = @(
    (Join-Path $BuildDir "csd2csb\csd2csb310_helper.exe"),
    (Join-Path $BuildDir "csd2csb\Release\csd2csb310_helper.exe"),
    (Join-Path $BuildDir "csd2csb310_helper.exe"),
    (Join-Path $BuildDir "Release\csd2csb310_helper.exe")
) | Where-Object { Test-Path $_ } | Select-Object -First 1
if ($Helper) {
    Copy-Item $Helper (Join-Path $Dist "csd2csb310_helper.exe")
    Write-Host "    3.10 helper: $Helper"
} else {
    Write-Warning "3.10 export helper not found; 3.10 export menu will report helper-not-found."
}
Copy-Item (Join-Path $Root "LICENSE") (Join-Path $Dist "LICENSE.txt") -ErrorAction SilentlyContinue
# Built-in Agent Skills are read from <app>/agent/skills at run time.
New-Item -ItemType Directory -Path (Join-Path $Dist "agent") -Force | Out-Null
Copy-Item (Join-Path $Root "packaging/agent/skills") (Join-Path $Dist "agent/skills") -Recurse

Write-Host "==> Deploying Qt runtime"
& $WinDeployQt --release --no-translations --compiler-runtime `
    (Join-Path $Dist "CSDStudio.exe")
if ($LASTEXITCODE -ne 0) { throw "windeployqt failed" }

# MinGW/Homebrew-style builds may still link zlib dynamically; MSVC + vcpkg
# static-md zlib needs nothing here. Copy the DLL when it is a real dependency.
if ($QtBin) {
    $zlibDlls = @("zlib1.dll", "libz.dll", "libz-1.dll")
    foreach ($dll in $zlibDlls) {
        $candidate = Join-Path $QtBin $dll
        if ((Test-Path $candidate) -and -not (Test-Path (Join-Path $Dist $dll))) {
            Copy-Item $candidate $Dist
        }
    }
}

Write-Host "==> Creating $Zip"
Compress-Archive -Path (Join-Path $Dist "*") -DestinationPath $Zip -CompressionLevel Optimal

Write-Host ""
Write-Host "Done: $Zip"
Write-Host ("Size: {0:N1} MB" -f ((Get-Item $Zip).Length / 1MB))
