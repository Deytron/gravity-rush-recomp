#!/bin/bash
# Stage the optimised arm64 libs and build the tester APK (release variant, debug-signed) -> friend_package/app-debug-arm64.apk
#   nativebuild/arm64-rel   (gen   , 30 fps)  -> libgravityport.so
#   nativebuild/arm64-rel60 (gen60s2, 60 fps) -> libgravityport60.so   (optional: skipped if missing)
set -e
cd "$(dirname "$0")"
SDK="${ANDROID_HOME:-$HOME/AppData/Local/Android/Sdk}"
export ANDROID_HOME=$SDK MSYS_NO_PATHCONV=1
(cd nativebuild/arm64-rel && PATH=$SDK/cmake/3.31.6/bin:$PATH ninja gravityport)
[ -d nativebuild/arm64-rel60 ] && (cd nativebuild/arm64-rel60 && PATH=$SDK/cmake/3.31.6/bin:$PATH ninja gravityport)
mkdir -p jnilibs-rel/arm64-v8a
cp nativebuild/arm64-rel/libgravityport.so jnilibs-rel/arm64-v8a/libgravityport.so
if [ -f nativebuild/arm64-rel60/libgravityport.so ]; then cp nativebuild/arm64-rel60/libgravityport.so jnilibs-rel/arm64-v8a/libgravityport60.so
else cp nativebuild/arm64-rel/libgravityport.so jnilibs-rel/arm64-v8a/libgravityport60.so; echo "WARNING: no 60 fps build, 60 fps option runs the 30 fps code"; fi
./gradlew.bat assembleRelease -q -Pabis=arm64-v8a -Pprebuilt="$(cygpath -m "$(pwd)")/jnilibs-rel"
mkdir -p friend_package
cp app/build/outputs/apk/release/app-release.apk friend_package/app-debug-arm64.apk
ls -la friend_package/app-debug-arm64.apk
