#!/bin/bash
# Configure, build and package the arm64-v8a APK.
#   tools/build_android.sh [--package-only] [--release] [--install]
set -euo pipefail
cd "$(dirname "$0")/.."
SDK=${ANDROID_HOME:-${ANDROID_SDK_ROOT:-$HOME/Android/Sdk}}
ABUILD=${DCP3_ANDROID_BUILD:-$PWD/build/android}
NDK=${ANDROID_NDK_HOME:-$(ls -d "$SDK"/ndk/* 2>/dev/null | sort -V | tail -1)}
DEPS=$PWD/deps/android-arm64
[ -f "$NDK/build/cmake/android.toolchain.cmake" ] || { echo "build_android: no NDK (set ANDROID_NDK_HOME)" >&2; exit 1; }
if [ ! -f "$DEPS/lib/libSDL3.so" ] || [ ! -f "$DEPS/lib/libglslang.a" ] \
        || [ ! -d "$DEPS/java/org/libsdl/app" ]; then
    ANDROID_NDK_HOME="$NDK" ./tools/build_android_deps.sh
fi
pkgargs=()
if [ "${1:-}" = "--package-only" ]; then
    shift
else
    [ -d build/ps3recomp ] || ./tools/setup_toolkit.sh
    cmake -Wno-deprecated -S android -B "$ABUILD" -G Ninja \
        -DCMAKE_TOOLCHAIN_FILE="$NDK/build/cmake/android.toolchain.cmake" \
        -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-31 -DANDROID_STL=c++_shared \
        -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_PREFIX_PATH="$DEPS" -DCMAKE_FIND_ROOT_PATH="$DEPS" \
        -DPS3RECOMP_DIR="$PWD/build/ps3recomp" \
        -DPS3RECOMP_RSX_VULKAN=ON
    cmake --build "$ABUILD" -j"${BUILD_JOBS:-4}"
fi
./tools/package_apk.sh "${pkgargs[@]}" "$@"
