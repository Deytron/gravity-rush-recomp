<#
.SYNOPSIS
    Fetches and verifies FAAD2 2.11.4 (GPL-2.0-or-later) into third_party/faad2/.

.DESCRIPTION
    Downloads the pinned standalone FAAD2 2.11.4 source archive from
    https://github.com/FreewareAdvancedAudio/faad2, verifies its SHA-256 hash,
    and extracts only the library sources and license files required by
    runtime/media_aac_new/ (omitting frontend CLI and unneeded build artifacts).

.PARAMETER Dest
    Destination directory. Defaults to <port_root>/third_party/faad2.

.PARAMETER Force
    Overwrite an existing destination directory.

.EXAMPLE
    powershell -ExecutionPolicy Bypass -File tools/fetch_aac.ps1
#>
[CmdletBinding()]
param(
    [string]$Dest = "",
    [switch]$Force
)

$ErrorActionPreference = "Stop"

$Version        = "2.11.4"
$ArchiveUrl     = "https://github.com/FreewareAdvancedAudio/faad2/archive/refs/tags/$Version.zip"
$FallbackUrl    = "https://github.com/knik0/faad2/archive/refs/tags/$Version.zip"
$ExpectedSha256 = "F4D3630FFDBF17EF17E358007C91D6B51E487DE0771DD2D3B3E994D4F0AD81FF"

$ScriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$PortRoot  = Split-Path -Parent $ScriptDir
if (-not $Dest) {
    $Dest = Join-Path $PortRoot "third_party\faad2"
}

$Marker = Join-Path $Dest "libfaad\decoder.c"
if ((Test-Path $Marker) -and (-not $Force)) {
    Write-Host "FAAD2 $Version already present at '$Dest'. Pass -Force to re-fetch."
    exit 0
}

$TmpRoot = Join-Path ([System.IO.Path]::GetTempPath()) ("gr_fetch_faad2_" + [Guid]::NewGuid().ToString("N"))
$ZipPath = Join-Path $TmpRoot "faad2-$Version.zip"
$ExtDir  = Join-Path $TmpRoot "extract"

New-Item -ItemType Directory -Force -Path $TmpRoot | Out-Null

try {
    Write-Host "Downloading FAAD2 $Version from $ArchiveUrl ..."
    try {
        Invoke-WebRequest -Uri $ArchiveUrl -OutFile $ZipPath -UseBasicParsing -Headers @{ "User-Agent" = "grport-fetch" }
    } catch {
        Write-Warning "Primary URL failed ($($_.Exception.Message)); trying fallback $FallbackUrl ..."
        Invoke-WebRequest -Uri $FallbackUrl -OutFile $ZipPath -UseBasicParsing -Headers @{ "User-Agent" = "grport-fetch" }
    }

    $ActualSha256 = (Get-FileHash -Path $ZipPath -Algorithm SHA256).Hash.ToUpperInvariant()
    if ($ActualSha256 -ne $ExpectedSha256) {
        throw "SHA-256 mismatch for FAAD2 $Version!`n  Expected: $ExpectedSha256`n  Actual:   $ActualSha256"
    }
    Write-Host "SHA-256 verified: $ActualSha256"

    Expand-Archive -Path $ZipPath -DestinationPath $ExtDir -Force
    $SrcRoot = Join-Path $ExtDir "faad2-$Version"
    if (-not (Test-Path (Join-Path $SrcRoot "libfaad\decoder.c"))) {
        throw "Unexpected archive layout: '$SrcRoot\libfaad\decoder.c' not found."
    }

    if (Test-Path $Dest) {
        Remove-Item -Recurse -Force $Dest
    }
    New-Item -ItemType Directory -Force -Path $Dest | Out-Null
    New-Item -ItemType Directory -Force -Path (Join-Path $Dest "include") | Out-Null

    # Copy only license/metadata, public headers, and libfaad sources (skip CLI frontend/docs)
    foreach ($file in @("COPYING", "README", "properties.json", "CMakeLists.txt")) {
        $p = Join-Path $SrcRoot $file
        if (Test-Path $p) {
            Copy-Item -Path $p -Destination (Join-Path $Dest $file) -Force
        }
    }
    foreach ($hdr in @("include\neaacdec.h", "include\faad.h.in")) {
        $p = Join-Path $SrcRoot $hdr
        if (Test-Path $p) {
            Copy-Item -Path $p -Destination (Join-Path $Dest $hdr) -Force
        }
    }
    Copy-Item -Path (Join-Path $SrcRoot "libfaad") -Destination (Join-Path $Dest "libfaad") -Recurse -Force

    $cCount = (Get-ChildItem -Path (Join-Path $Dest "libfaad") -Filter "*.c").Count
    Write-Host "Installed FAAD2 $Version (GPL-2.0-or-later, $cCount C files) into '$Dest'."
} finally {
    if (Test-Path $TmpRoot) {
        Remove-Item -Recurse -Force $TmpRoot -ErrorAction SilentlyContinue
    }
}
