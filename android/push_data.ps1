# Pushes game data + runtime support files to an emulator/phone over adb (developer use; the friend copies by hand,
# see port/meta/android_build.md).   .\push_data.ps1 [-Serial emulator-5554] [-SkipGame]
param([string]$Serial = "", [switch]$SkipGame, [string]$Package = "com.gravityport.app")
$ErrorActionPreference = "Continue"   # adb writes progress to stderr
$adb = "$env:LOCALAPPDATA\Android\Sdk\platform-tools\adb.exe"
$a = @(); if ($Serial) { $a = @("-s", $Serial) }
$root = (Resolve-Path "$PSScriptRoot\..\..").Path
$dst = "/sdcard/Android/data/$Package/files"
& $adb @a shell "mkdir -p $dst/ux0/app $dst/shaders $dst/meta $dst/save"
if (-not $SkipGame) {
    # the app dir; Gravite.psarc is ~1.5 GB
    & $adb @a push "$root\vita\ux0\app\PCSA00011" "$dst/ux0/app/"
}
& $adb @a push "$root\reverse\PCSA00011\eboot.bin.elf" "$dst/eboot.bin.elf"
& $adb @a push "$root\port\shadertool\out\." "$dst/shaders/"
& $adb @a push "$root\port\meta\functions.json" "$dst/meta/functions.json"
Write-Host "done -> $dst"
