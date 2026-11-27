param(
    [ValidateSet("Debug", "Release")]
    [string]$Configuration = "Debug",
    [switch]$Clean
)

$ErrorActionPreference = "Stop"

$PortRoot = Split-Path -Parent $MyInvocation.MyCommand.Path
$AndroidDir = Join-Path $PortRoot "android"
$SdkDir = if ($env:ANDROID_HOME) { $env:ANDROID_HOME } elseif ($env:ANDROID_SDK_ROOT) { $env:ANDROID_SDK_ROOT } else { "$env:LOCALAPPDATA\Android\Sdk" }

if (-not (Test-Path $SdkDir)) {
    throw "Android SDK not found at '$SdkDir'. Set ANDROID_HOME or install the SDK."
}

$env:ANDROID_HOME = $SdkDir
$env:ANDROID_SDK_ROOT = $SdkDir

$LocalProps = Join-Path $AndroidDir "local.properties"
if (-not (Test-Path $LocalProps)) {
    $escaped = $SdkDir.Replace("\", "\\")
    Set-Content -Path $LocalProps -Value "sdk.dir=$escaped" -Encoding ASCII
}

$Gradlew = Join-Path $AndroidDir "gradlew.bat"
if (-not (Test-Path $Gradlew)) {
    throw "Gradle wrapper not found at '$Gradlew'."
}

$Task = if ($Configuration -eq "Release") { "assembleRelease" } else { "assembleDebug" }
$GradleArgs = @()
if ($Clean) {
    $GradleArgs += "clean"
}
$GradleArgs += $Task

Write-Host "Building Gravity Rush Port ($Configuration, ABIs: arm64-v8a, x86_64)..."
Push-Location $AndroidDir
try {
    & $Gradlew @GradleArgs
    if ($LASTEXITCODE -ne 0) {
        throw "Gradle build failed with exit code $LASTEXITCODE"
    }
} finally {
    Pop-Location
}

$ApkRel = if ($Configuration -eq "Release") {
    "app\build\outputs\apk\release\app-release-unsigned.apk"
} else {
    "app\build\outputs\apk\debug\app-debug.apk"
}
$ApkPath = Join-Path $AndroidDir $ApkRel
if (Test-Path $ApkPath) {
    $SizeMB = [Math]::Round((Get-Item $ApkPath).Length / 1MB, 2)
    Write-Host "APK built: $ApkPath ($SizeMB MB)"
} else {
    Write-Warning "Build finished, expected APK not found at $ApkPath"
}
