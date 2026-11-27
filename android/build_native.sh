#!/bin/bash
# usage: build_native.sh <name> <genDir> [ninja target]   -> nativebuild/<name> (Release, arm64)
set -e
NAME=$1; GEN=$2
SDK="${ANDROID_HOME:-$(cygpath -m "$HOME")/AppData/Local/Android/Sdk}"
NDK=$SDK/ndk/27.0.12077973
export PATH=$SDK/cmake/3.31.6/bin:$PATH MSYS_NO_PATHCONV=1
cd "$(dirname "$0")"
if [ ! -f nativebuild/$NAME/build.ninja ]; then
cmake -S app/src/main/cpp -B nativebuild/$NAME -G Ninja -DCMAKE_TOOLCHAIN_FILE=$NDK/build/cmake/android.toolchain.cmake \
 -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-29 -DANDROID_STL=c++_static -DANDROID_SUPPORT_FLEXIBLE_PAGE_SIZES=ON \
 -DCMAKE_BUILD_TYPE=Release -DANDROID_NDK=$NDK -DGR_GEN_DIR=$GEN "-DGR_GEN_OPT=-O2;-g0" -DGR_MAX_GEN_JOBS=3
fi
cd nativebuild/$NAME && ninja ${3:-gravityport}
