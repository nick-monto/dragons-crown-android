#!/bin/bash
# Build SDL3 and glslang for the Linux host (headless SDL3 is enough for dev).
set -euo pipefail
cd "$(dirname "$0")/.."
SRC=$PWD/deps/src/host
PREFIX=$PWD/deps/host
mkdir -p "$SRC" "$PREFIX"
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
fetch libsdl-org/SDL "$SRC/SDL3" "$SDL_REV"
fetch KhronosGroup/glslang "$SRC/glslang" "$GLSLANG_REV"
fetch KhronosGroup/SPIRV-Tools "$SRC/glslang/External/spirv-tools" "$SPIRV_TOOLS_REV"
fetch KhronosGroup/SPIRV-Headers "$SRC/glslang/External/spirv-tools/external/spirv-headers" "$SPIRV_HEADERS_REV"
cmake -S "$SRC/SDL3" -B "$SRC/../build-host-sdl3" -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_INSTALL_PREFIX="$PREFIX" -DSDL_SHARED=ON -DSDL_STATIC=OFF -DSDL_TESTS=OFF \
    -DSDL_EXAMPLES=OFF -DSDL_TEST_LIBRARY=OFF -DSDL_X11=OFF -DSDL_WAYLAND=OFF -DSDL_KMSDRM=OFF \
    -DSDL_ALSA=OFF -DSDL_PULSEAUDIO=OFF -DSDL_JACK=OFF -DSDL_PIPEWIRE=OFF -DSDL_ESD=OFF -DSDL_ARTS=OFF \
    -DSDL_DBUS=OFF -DSDL_IBUS=OFF -DSDL_LIBUDEV=OFF -DSDL_UNIX_CONSOLE_BUILD=ON
cmake --build "$SRC/../build-host-sdl3"
cmake --install "$SRC/../build-host-sdl3"
cmake -S "$SRC/glslang" -B "$SRC/../build-host-glslang" -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_INSTALL_PREFIX="$PREFIX" -DBUILD_SHARED_LIBS=OFF -DENABLE_OPT=ON -DENABLE_HLSL=ON \
    -DGLSLANG_TESTS=OFF -DENABLE_GLSLANG_BINARIES=OFF -DGLSLANG_ENABLE_INSTALL=ON \
    -DSPIRV_SKIP_TESTS=ON -DSPIRV_SKIP_EXECUTABLES=ON
cmake --build "$SRC/../build-host-glslang"
cmake --install "$SRC/../build-host-glslang"
echo "host deps: $PREFIX"
