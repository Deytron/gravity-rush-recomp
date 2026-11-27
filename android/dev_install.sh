#!/bin/bash
# dev loop (x86_64 emulator): ninja (android/nativebuild/<abi>) -> prebuilt jniLibs -> gradle (no CMake) -> adb install + launch
set -e
ABI=${1:-x86_64}
SDK="${ANDROID_HOME:-$HOME/AppData/Local/Android/Sdk}"
export PATH=$SDK/cmake/3.31.6/bin:$PATH ANDROID_HOME=$SDK MSYS_NO_PATHCONV=1
cd "$(dirname "$0")"
(cd nativebuild/$ABI && ninja gravityport)
mkdir -p jnilibs-dev/$ABI && cp nativebuild/$ABI/libgravityport.so jnilibs-dev/$ABI/
./gradlew.bat assembleDebug -q -Pabis=$ABI -Pprebuilt="$(cygpath -m "$(pwd)")/jnilibs-dev"
$SDK/platform-tools/adb.exe install -r "$(dirname "$0")/app/build/outputs/apk/debug/app-debug.apk"
$SDK/platform-tools/adb.exe logcat -c
$SDK/platform-tools/adb.exe shell am force-stop com.gravityport.app
$SDK/platform-tools/adb.exe shell am start -n com.gravityport.app/.MainActivity
