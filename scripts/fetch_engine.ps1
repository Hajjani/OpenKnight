#Requires -Version 5.1
<#
.SYNOPSIS
  Download the official Stockfish binary for Windows into .engines\.
.DESCRIPTION
  Stockfish is third-party GPLv3 software: it is NOT part of OpenKnight and is
  not covered by OpenKnight's own license. See docs\LICENSES.md.
#>
[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'

$Root = Split-Path -Parent $PSScriptRoot
$Dest = Join-Path $Root '.engines'
$Target = Join-Path $Dest 'stockfish.exe'

if (Test-Path $Target) {
  Write-Host "Stockfish already present at $Target"
  exit 0
}

$headers = @{ 'User-Agent' = 'OpenKnight' }
Write-Host 'Fetching latest Stockfish release metadata...'
$release = Invoke-RestMethod -Uri 'https://api.github.com/repos/official-stockfish/Stockfish/releases/latest' -Headers $headers

$assets = @($release.assets | Where-Object { $_.name -match '^stockfish-windows.*\.zip$' })
if ($assets.Count -eq 0) {
  throw 'No Windows Stockfish zip asset was found in the latest release.'
}

$asset = $assets | Where-Object { $_.name -match 'avx2' } | Select-Object -First 1
if (-not $asset) {
  $asset = $assets | Where-Object { $_.name -match 'x86-64|x64' } | Select-Object -First 1
}
if (-not $asset) {
  $asset = $assets | Select-Object -First 1
}

$tmp = Join-Path ([IO.Path]::GetTempPath()) ('openknight-stockfish-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $tmp | Out-Null
try {
  $zip = Join-Path $tmp 'stockfish.zip'
  Write-Host "Downloading $($asset.browser_download_url)"
  Invoke-WebRequest -Uri $asset.browser_download_url -OutFile $zip -Headers $headers -UseBasicParsing

  $extract = Join-Path $tmp 'extract'
  Expand-Archive -Path $zip -DestinationPath $extract -Force

  $exe = Get-ChildItem -Path $extract -Recurse -File -Filter 'stockfish*.exe' | Select-Object -First 1
  if (-not $exe) {
    throw 'Downloaded archive did not contain a stockfish executable.'
  }

  New-Item -ItemType Directory -Force -Path $Dest | Out-Null
  Copy-Item -Path $exe.FullName -Destination $Target -Force

  $copying = Get-ChildItem -Path $extract -Recurse -File -Filter 'Copying.txt' | Select-Object -First 1
  if ($copying) {
    Copy-Item -Path $copying.FullName -Destination (Join-Path $Dest 'Copying.txt') -Force
  } else {
    try {
      Invoke-WebRequest -Uri 'https://raw.githubusercontent.com/official-stockfish/Stockfish/master/Copying.txt' `
        -OutFile (Join-Path $Dest 'Copying.txt') -Headers $headers -UseBasicParsing
    } catch {
      Write-Warning 'Could not download Stockfish Copying.txt; see docs\LICENSES.md.'
    }
  }

  Write-Host "Stockfish installed at $Target"
  Write-Host "GPLv3 license/notice text: $(Join-Path $Dest 'Copying.txt')"
  Write-Host "If needed, set OPENKNIGHT_ENGINE=$Target"
} finally {
  Remove-Item -Path $tmp -Recurse -Force -ErrorAction SilentlyContinue
}
