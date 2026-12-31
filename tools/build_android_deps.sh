#!/bin/bash
# The libraries the Android build links, built with the NDK for arm64-v8a.
#
#   tools/build_android_deps.sh        -> deps/android-arm64 (git-ignored)
#
#   SDL3          the activity, the window and its Vulkan surface, pads,
#                 touch and audio; libSDL3.so, shipped in the APK beside
#                 libmain.so, with SDL's own Java classes (tools/package_apk.sh)
#   glslang       HLSL -> SPIR-V for the Vulkan engine's shaders, with
#                 SPIRV-Tools for its HLSL legalization passes (static)
#
# The sources are the same pinned revisions as tools/build_host_deps.sh
# (deps/src/host). ANDROID_NDK_HOME picks the NDK
# (default: the newest under ~/Android/Sdk/ndk); ANDROID_API the
# oldest Android the build runs on (default 31, Android 12).
set -euo pipefail
cd "$(dirname "$0")/.."
NDK=${ANDROID_NDK_HOME:-$(ls -d "$HOME"/Android/Sdk/ndk/* 2>/dev/null | sort -V | tail -1)}
[ -f "$NDK/build/cmake/android.toolchain.cmake" ] || { echo "build_android_deps: no NDK (ANDROID_NDK_HOME)"; exit 1; }
API=${ANDROID_API:-31}
PREFIX=$PWD/deps/android-arm64
SRC=$PWD/deps/src
SDL_REV=4efb4a0d95e8187a77f2574d197e6843e483c5bf    # release-3.4.22
GLSLANG_REV=e1b562a8bed273a02f30b59b66a5d499793cede5 # 16.6.0
SPIRV_TOOLS_REV=ef96ed763b43b59b33b31b362f09a02b729fa1c9 # v2026.4
SPIRV_HEADERS_REV=496543121ce6419f23d6fa5d7194ba66c36212d2 # vulkan-sdk-1.4.363.0
fetch() {   # repo dir commit
    if [ -d "$2/.git" ]; then
        actual=$(git -C "$2" rev-parse HEAD 2>/dev/null || true)
        if [ "$actual" != "$3" ]; then
            echo "Expected $3 in $2 (found ${actual:-none}). Move the existing checkout aside and rerun." >&2
            exit 1
        fi
        return
    fi
    rm -rf "$2"
    mkdir -p "$(dirname "$2")"
    git init -q "$2"
    git -C "$2" remote add origin "https://github.com/$1.git"
    git -C "$2" fetch -q --depth 1 origin "$3"
    git -C "$2" checkout -q --detach FETCH_HEAD
}
mkdir -p "$SRC" "$PREFIX"
fetch libsdl-org/SDL               "$SRC/SDL3"                                            "$SDL_REV"
fetch KhronosGroup/glslang         "$SRC/glslang"                                         "$GLSLANG_REV"
fetch KhronosGroup/SPIRV-Tools     "$SRC/glslang/External/spirv-tools"                    "$SPIRV_TOOLS_REV"
fetch KhronosGroup/SPIRV-Headers   "$SRC/glslang/External/spirv-tools/external/spirv-headers" "$SPIRV_HEADERS_REV"
# -ffile-prefix-map: __FILE__ in the libraries' asserts and logs would otherwise
# carry this machine's source directory (a home directory) into what ships.
common=(-G Ninja -DCMAKE_BUILD_TYPE=Release
        -DCMAKE_TOOLCHAIN_FILE="$NDK/build/cmake/android.toolchain.cmake"
        -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM="android-$API" -DANDROID_STL=c++_shared
        -DANDROID_SUPPORT_FLEXIBLE_PAGE_SIZES=ON
        -DCMAKE_INSTALL_PREFIX="$PREFIX" -DCMAKE_PREFIX_PATH="$PREFIX"
        -DCMAKE_FIND_ROOT_PATH="$PREFIX"
        -DCMAKE_C_FLAGS="-ffile-prefix-map=$SRC=." -DCMAKE_CXX_FLAGS="-ffile-prefix-map=$SRC=.")
build() {   # name source-dir cmake-args...
    local name=$1 src=$2; shift 2
    echo "== $name"
    cmake -Wno-deprecated -S "$src" -B "$SRC/build-android-$name" "${common[@]}" "$@" > "$SRC/build-android-$name.log"
    cmake --build "$SRC/build-android-$name" >> "$SRC/build-android-$name.log"
    cmake --install "$SRC/build-android-$name" >> "$SRC/build-android-$name.log"
}
build SDL3 "$SRC/SDL3" -DSDL_SHARED=ON -DSDL_STATIC=OFF -DSDL_TEST_LIBRARY=OFF -DSDL_TESTS=OFF \
      -DSDL_EXAMPLES=OFF
build glslang "$SRC/glslang" -DBUILD_SHARED_LIBS=OFF -DENABLE_OPT=ON -DGLSLANG_TESTS=OFF \
      -DENABLE_GLSLANG_BINARIES=OFF -DGLSLANG_ENABLE_INSTALL=ON -DSPIRV_SKIP_TESTS=ON \
      -DSPIRV_SKIP_EXECUTABLES=ON
# SDL's Java side (org.libsdl.app), the same version as libSDL3.so
rm -rf "$PREFIX/java"
mkdir -p "$PREFIX/java"
cp -R "$SRC/SDL3/android-project/app/src/main/java/org" "$PREFIX/java/"
echo "deps: $PREFIX (Android $API, arm64-v8a, NDK $(basename "$NDK"))"
