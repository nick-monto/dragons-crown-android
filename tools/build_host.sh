#!/bin/bash
# Linux host development build (headless Vulkan via llvmpipe).
set -euo pipefail
cd "$(dirname "$0")/.."
./tools/setup_toolkit.sh
[ -d deps/host ] || ./tools/build_host_deps.sh
cmake -S port -B build/ps3/host -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo \
    -DCMAKE_PREFIX_PATH="$PWD/deps/host" \
    -DPS3RECOMP_DIR="$PWD/build/ps3recomp" \
    -DPS3RECOMP_RSX_VULKAN=ON
cmake --build build/ps3/host -j"${BUILD_JOBS:-8}"
