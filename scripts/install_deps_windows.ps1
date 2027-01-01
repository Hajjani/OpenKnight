#Requires -Version 5.1
<#
.SYNOPSIS
  Install OpenKnight build/runtime dependencies on Windows.
.DESCRIPTION
  Installs MSYS2 (if missing) and the UCRT64 toolchain: C++17 compiler, CMake,
  GNU make, curl and Python 3. Stockfish is installed from MSYS2 if available,
  otherwise scripts\fetch_engine.ps1 downloads the official Windows binary.
  OpenKnight uses POSIX APIs, so build it from an MSYS2 UCRT64 shell.
#>
[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'

function Write-Log([string]$Message) { Write-Host "[deps] $Message" }
function Write-Warn([string]$Message) { Write-Warning $Message }

if ($env:OS -ne 'Windows_NT') {
  throw 'This script is for Windows. On Linux/macOS/BSD use scripts/install_deps.sh.'
}

$Root = Split-Path -Parent $PSScriptRoot

$msysCandidates = @(
  $env:MSYS2_ROOT,
  'C:\msys64',
  'C:\tools\msys64',
  (Join-Path $env:LOCALAPPDATA 'Programs\msys64')
) | Where-Object { $_ -and (Test-Path $_) }

function Find-Msys2 {
  foreach ($candidate in $msysCandidates) {
    $bash = Join-Path $candidate 'usr\bin\bash.exe'
    if ((Test-Path $bash) -and (Test-Path (Join-Path $candidate 'usr\bin\pacman.exe'))) {
      return $candidate
    }
  }
  return $null
}

$msys = Find-Msys2
if (-not $msys) {
  Write-Log 'MSYS2 not found; installing with winget...'
  if (-not (Get-Command winget -ErrorAction SilentlyContinue)) {
    throw 'winget is required to install MSYS2 automatically. Install MSYS2 from https://www.msys2.org and re-run this script.'
  }
  & winget install --id MSYS2.MSYS2 --exact --accept-package-agreements --accept-source-agreements
  $msys = Find-Msys2
  if (-not $msys) {
    throw 'MSYS2 installation did not complete or was installed to an unknown path. Install it manually and re-run this script.'
  }
}

$bash = Join-Path $msys 'usr\bin\bash.exe'
Write-Log "Using MSYS2 at $msys"

Write-Log 'Installing C++17 toolchain, CMake, make, curl, and Python 3...'
$packages = @(
  'base-devel',
  'mingw-w64-ucrt-x86_64-toolchain',
  'mingw-w64-ucrt-x86_64-cmake',
  'mingw-w64-ucrt-x86_64-curl',
  'mingw-w64-ucrt-x86_64-python'
) -join ' '

$installCmd = "set -e; pacman -Syu --noconfirm; pacman -S --needed --noconfirm $packages"
& $bash -lc $installCmd
if ($LASTEXITCODE -ne 0) {
  throw "MSYS2 package installation failed (exit code $LASTEXITCODE)."
}

Write-Log 'Installing Stockfish from MSYS2 if available...'
$engineCmd = 'if pacman -Si mingw-w64-ucrt-x86_64-stockfish >/dev/null 2>&1; then pacman -S --needed --noconfirm mingw-w64-ucrt-x86_64-stockfish; else exit 42; fi'
& $bash -lc $engineCmd
$engineStatus = $LASTEXITCODE

function Find-Stockfish {
  $candidates = @(
    (Join-Path $msys 'ucrt64\bin\stockfish.exe'),
    (Join-Path $msys 'mingw64\bin\stockfish.exe'),
    (Join-Path $Root '.engines\stockfish.exe')
  )
  foreach ($candidate in $candidates) {
    if (Test-Path $candidate) { return $candidate }
  }
  return $null
}

$stockfish = Find-Stockfish
if (-not $stockfish) {
  Write-Log 'Stockfish not packaged by MSYS2; downloading the official Windows build...'
  $fetcher = Join-Path $PSScriptRoot 'fetch_engine.ps1'
  if (Test-Path $fetcher) {
    & $fetcher
  }
  $stockfish = Find-Stockfish
}

if ($stockfish) {
  Write-Log "OK: Stockfish at $stockfish"
  if ($stockfish -like '*\.engines\*') {
    Write-Log "Set OPENKNIGHT_ENGINE=$stockfish when starting the server if auto-discovery does not find it."
  }
} else {
  Write-Warn 'Stockfish is not installed. Install it manually and set OPENKNIGHT_ENGINE to stockfish.exe.'
}

Write-Log 'Dependencies installed.'
Write-Log "Open an MSYS2 UCRT64 shell, cd to '$Root', then build with:"
Write-Log "  export PATH=\"$($msys.Replace('\','/'))/ucrt64/bin:\$PATH\""
Write-Log '  cmake -S . -B build -DCMAKE_BUILD_TYPE=Release'
Write-Log '  cmake --build build -j'
Write-Log '  ./build/openknight-server.exe'
