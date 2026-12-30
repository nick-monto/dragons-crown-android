# Android arm64-v8a build: libmain.so (the Dragon's Crown PS3 runner).
# SDL3 and glslang are built and installed by tools/build_android_deps.sh into
# deps/android-arm64; pass that prefix in CMAKE_PREFIX_PATH.
cmake_minimum_required(VERSION 3.20)
project(DragonCrownPs3Android C CXX)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

if(NOT ANDROID OR NOT CMAKE_ANDROID_ARCH_ABI STREQUAL "arm64-v8a")
    message(FATAL_ERROR "android/ is the arm64-v8a build: use the NDK toolchain with ANDROID_ABI=arm64-v8a")
endif()

# The ISO reader wraps libc file calls with -Wl,--wrap; keep them unfortified
# so calls keep their plain names (__wrap_fopen, __wrap_open, ...).
add_compile_options(-U_FORTIFY_SOURCE)
set(PS3RECOMP_RSX_VULKAN ON CACHE BOOL "" FORCE)
add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../port" port)
