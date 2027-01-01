cmake_minimum_required(VERSION 3.20)
project(DragonCrownPs3
    VERSION 0.1.1
    LANGUAGES C CXX
    DESCRIPTION "Dragon's Crown (PS3 BLUS30767) runtime for Android/Linux with ps3recomp"
)

# ---------------------------------------------------------------------------
# Standards
# ---------------------------------------------------------------------------
set(CMAKE_C_STANDARD 17)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Prefer Ninja if available
if(NOT CMAKE_GENERATOR MATCHES "Ninja" AND NOT DEFINED ENV{CMAKE_GENERATOR})
    message(STATUS "Tip: use -G Ninja for faster builds")
endif()

# ---------------------------------------------------------------------------
# ps3recomp toolkit checkout
# ---------------------------------------------------------------------------
# PS3RECOMP_DIR is the toolkit checkout: include/, runtime/, libs/, tools/.
# PPU code and SPU images/jobs are decoded and translated at runtime from the
# user's EBOOT.ELF; no static PPU or SPU lift is compiled into the app.
#
if(NOT DEFINED PS3RECOMP_DIR)
    get_filename_component(PS3RECOMP_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../" ABSOLUTE)
endif()
get_filename_component(PS3RECOMP_DIR "${PS3RECOMP_DIR}" ABSOLUTE)

message(STATUS "ps3recomp SDK:   ${PS3RECOMP_DIR}")

# ---------------------------------------------------------------------------
# ps3recomp runtime library
# ---------------------------------------------------------------------------
# Built from source as a subdirectory rather than imported as a prebuilt
# archive. A static library carries none of its own link requirements, so an
# imported one arrives without SDL3, pthreads, the Metal frameworks or the
# Winsock/XInput imports -- the link then fails on every platform for a
# different reason. add_subdirectory hands all of that over with the target.
add_subdirectory("${PS3RECOMP_DIR}" "${CMAKE_BINARY_DIR}/ps3recomp_sdk"
                 EXCLUDE_FROM_ALL)

# ---------------------------------------------------------------------------
# The HLE NID table
# ---------------------------------------------------------------------------
# Maps each firmware import NID onto the handler in the runtime that answers
# it. Generate the canonical every-module table, which is what the toolkit's
# own boot harness uses.
find_package(Python3 COMPONENTS Interpreter REQUIRED)
set(HLE_NID_TABLE "${CMAKE_CURRENT_BINARY_DIR}/ppu_hle_nids.cpp")
# The generator discovers handlers from library definitions. Rebuild when
# an existing module changes, and reconfigure when a new module is added.
file(GLOB_RECURSE HLE_NID_SOURCES CONFIGURE_DEPENDS
    "${PS3RECOMP_DIR}/libs/*.c")
# A removed input cannot make the output older than a remaining dependency.
# Track the list itself so deletions also remove stale handler references.
set(HLE_NID_SOURCE_LIST "${CMAKE_CURRENT_BINARY_DIR}/hle_nid_sources.txt")
file(GENERATE OUTPUT "${HLE_NID_SOURCE_LIST}" CONTENT "${HLE_NID_SOURCES}\n")
add_custom_command(
    OUTPUT "${HLE_NID_TABLE}"
    COMMAND "${Python3_EXECUTABLE}"
            "${PS3RECOMP_DIR}/tools/gen_hle_nids.py"
            --out "${HLE_NID_TABLE}" --all
    DEPENDS "${PS3RECOMP_DIR}/tools/gen_hle_nids.py"
            "${PS3RECOMP_DIR}/tools/nid_database.py"
            ${HLE_NID_SOURCES} "${HLE_NID_SOURCE_LIST}"
    COMMENT "Generating the HLE NID -> handler table")
message(STATUS "HLE NID table:   generated (every module)")

# ---------------------------------------------------------------------------
# The game executable
# ---------------------------------------------------------------------------
# The PPU boot scaffold is compiled here rather than taken from the runtime
# library; it includes the port's generic ppu_recomp.h compatibility header.
set(PS3RECOMP_SCAFFOLD
    "${PS3RECOMP_DIR}/runtime/ppu/ppu_loader.cpp"
    "${PS3RECOMP_DIR}/runtime/ppu/ppu_hle.cpp"
    "${PS3RECOMP_DIR}/runtime/ppu/ppu_fs.cpp"
    "${PS3RECOMP_DIR}/runtime/ppu/ppu_sysprx.cpp"
)

set(PORT_SOURCES
    main.cpp
    port_extension.cpp
    guest_image.cpp
    ppu_decode.cpp
    ppu_interp.cpp
    ppu_runtime.cpp
    a64_emit.cpp
    jit_code_mem.cpp
    ppu_jit.cpp
    spu_jit.cpp
    ppu_vmx.cpp
    ${PS3RECOMP_SCAFFOLD}
    ${HLE_NID_TABLE}
)
if(ANDROID)
    list(APPEND PORT_SOURCES ps3_android.cpp ps3_touch.cpp deck_live.cpp isofs.c android_perf.cpp)
    add_library(${PROJECT_NAME} SHARED ${PORT_SOURCES})
    set_target_properties(${PROJECT_NAME} PROPERTIES OUTPUT_NAME main POSITION_INDEPENDENT_CODE ON)
    find_package(SDL3 CONFIG REQUIRED)
    # Android: custom Vulkan drivers through libadrenotools (BSD-2-Clause).
    # The engine loads files/drivers/<name> via RSX_VULKAN_DRIVER; its hook
    # libraries are packaged beside libmain.so in the app's native library dir.
    add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../third_party/libadrenotools"
                     "${CMAKE_BINARY_DIR}/libadrenotools")
    foreach(_hook IN ITEMS hook_impl main_hook file_redirect_hook gsl_alloc_hook)
        if(TARGET ${_hook})
            target_link_options(${_hook} PRIVATE -Wl,-z,max-page-size=16384)
        endif()
    endforeach()
    target_link_libraries(${PROJECT_NAME} PRIVATE SDL3::SDL3 log android dl "$<LINK_ONLY:adrenotools>")
    target_compile_options(${PROJECT_NAME} PRIVATE -U_FORTIFY_SOURCE)
    target_link_options(${PROJECT_NAME} PRIVATE
        -Wl,-z,max-page-size=16384
        -Wl,--wrap=fopen,--wrap=fopen64,--wrap=open,--wrap=open64,--wrap=openat,--wrap=fdopen,--wrap=fileno
        -Wl,--wrap=fstat,--wrap=fstat64,--wrap=stat,--wrap=stat64,--wrap=lstat,--wrap=access,--wrap=close
        -Wl,--wrap=read,--wrap=pread,--wrap=pread64,--wrap=lseek,--wrap=lseek64
        -Wl,--wrap=opendir,--wrap=readdir,--wrap=readdir64,--wrap=closedir,--wrap=rewinddir)
else()
    add_executable(${PROJECT_NAME} ${PORT_SOURCES})
endif()

# app.rc carries the icon, the version block and the manifest, and needs a
# resource compiler. Listing it as a source on a host that has none is not a
# link error, it is a "no rule to make" for a file nothing can consume.
if(WIN32 AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/app.rc")
    target_sources(${PROJECT_NAME} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/app.rc")
endif()

target_include_directories(${PROJECT_NAME} PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}"              # generic ppu_recomp.h compatibility header
    "${PS3RECOMP_DIR}/include"
    "${PS3RECOMP_DIR}/runtime/ppu"
    "${PS3RECOMP_DIR}/runtime/spu"
    "${PS3RECOMP_DIR}/runtime/memory"
    "${PS3RECOMP_DIR}/runtime/syscalls"
    "${PS3RECOMP_DIR}/runtime/platform"        # win32_compat.h and friends
    "${PS3RECOMP_DIR}/libs/video"
    "${PS3RECOMP_DIR}/libs/input"
)

target_link_libraries(${PROJECT_NAME} PRIVATE
    ps3recomp_runtime
)

# The runtime is C++, and on Apple also Objective-C. Letting CMake infer the
# link language from the generated C would leave the C++ standard library out.
set_target_properties(${PROJECT_NAME} PROPERTIES LINKER_LANGUAGE CXX)

# Windows system import libraries. dbghelp symbolizes crash-handler addresses
# against the PDB, user32 and gdi32 are what the backend's window and its GDI
# present are made of, and winmm is timeBeginPeriod. None of the four names
# anything a POSIX linker can find; the D3D12 backend's own imports come in
# through the #pragma comment(lib) in libs/video/rsx_d3d12_backend.c.
if(WIN32)
    target_link_libraries(${PROJECT_NAME} PRIVATE
        dbghelp
        user32
        gdi32
        winmm
    )
endif()

# ---------------------------------------------------------------------------
# Compiler-specific flags
# ---------------------------------------------------------------------------
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(${PROJECT_NAME} PRIVATE
        -Wall -Wextra -Wno-unused-parameter
        -fno-strict-aliasing
        -fwrapv
        # Keep unset build types optimized for the runtime hot paths.
        $<$<NOT:$<CONFIG:Debug,Release,RelWithDebInfo,MinSizeRel>>:-O2>
    )
elseif(MSVC)
    target_compile_options(${PROJECT_NAME} PRIVATE
        /W3 /wd4100 /wd4244 /wd4267
        /Zc:__cplusplus         # report correct __cplusplus value
    )
    target_compile_definitions(${PROJECT_NAME} PRIVATE
        _CRT_SECURE_NO_WARNINGS
    )
endif()

# ---------------------------------------------------------------------------
# Build extensions (optional; see cmake/PortExtensions.cmake)
# ---------------------------------------------------------------------------
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/PortExtensions.cmake")
port_apply_extensions(${PROJECT_NAME})

# ---------------------------------------------------------------------------
# Install
# ---------------------------------------------------------------------------
if(NOT ANDROID)
    install(TARGETS ${PROJECT_NAME} RUNTIME DESTINATION bin)
endif()

# ---------------------------------------------------------------------------
# The window launcher (macOS)
# ---------------------------------------------------------------------------
# A title that replaces its executable (sys_game_process_exitspawn, done by a
# port as an exec) loses its window with the old process image. The launcher
# holds the window for the whole session instead: it runs the port with
# PS3RECOMP_HOST_SURFACES set, the Metal backend renders into IOSurfaces it
# shares (libs/video/rsx_host_surface.h), and the image an exec brings up
# attaches to the same window again. One Objective-C file and no runtime
# library, so it builds in seconds:
#
#   ./MyGameRecomp_window [--title T] [--size WxH] -- ./MyGameRecomp <args>
if(APPLE)
    enable_language(OBJC)
    add_executable(${PROJECT_NAME}_window "${PS3RECOMP_DIR}/tools/host_window/host_window.m")
    target_include_directories(${PROJECT_NAME}_window PRIVATE "${PS3RECOMP_DIR}/libs/video")
    target_compile_definitions(${PROJECT_NAME}_window PRIVATE HOST_WINDOW_TITLE="${PROJECT_NAME}")
    target_compile_options(${PROJECT_NAME}_window PRIVATE -fobjc-arc -Wall -Wextra -Wno-unused-parameter)
    target_link_libraries(${PROJECT_NAME}_window PRIVATE
        "-framework AppKit" "-framework Metal" "-framework QuartzCore" "-framework IOSurface")
    install(TARGETS ${PROJECT_NAME}_window RUNTIME DESTINATION bin)
endif()
