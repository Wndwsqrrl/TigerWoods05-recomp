cmake_minimum_required(VERSION 3.20)
project(tw2005_recomp LANGUAGES C CXX)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# The C++ runtime is linked in: a release starts on a PC without the Visual C++
# redistributable.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "64-bit host required (x86_64 or arm64)")
endif()

# ---------------------------------------------------------------------------
# xboxrecomp toolkit: this repo's own copy in third_party/xboxrecomp (changes
# recorded in its VENDORED.txt). SDL3 is still referenced in place from the
# shared workspace.
# ---------------------------------------------------------------------------
set(TW05_MLB_ROOT "D:/recomp-work/mlb2k5 recomp xbox" CACHE PATH "Shared recomp workspace holding third_party/SDL")
set(TW05_XBOXRECOMP_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/xboxrecomp")
set(TW05_SDL_DIR "${TW05_MLB_ROOT}/third_party/SDL")
foreach(_d ${TW05_XBOXRECOMP_DIR} ${TW05_SDL_DIR})
    if(NOT EXISTS "${_d}/CMakeLists.txt")
        message(FATAL_ERROR "missing shared dependency: ${_d} (set TW05_MLB_ROOT)")
    endif()
endforeach()

# Runtime defaults (main.cpp applies them unless the environment overrides).
option(TW05_GUEST_LOCK "Default RECOMP_GUEST_LOCK=1 (single guest CPU)" ON)
if(ANDROID OR (UNIX AND NOT APPLE))
    option(TW05_EXT_VMA "Default RECOMP_EXT_VMA=1 (one 4 GB guest reservation)" ON)
else()
    set(TW05_EXT_VMA OFF)
endif()

# ---------------------------------------------------------------------------
# SDL3 (static, OpenGL + OpenGL ES).
# ---------------------------------------------------------------------------
set(SDL_SHARED OFF CACHE BOOL "" FORCE)
set(SDL_STATIC ON CACHE BOOL "" FORCE)
set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
set(SDL_TESTS OFF CACHE BOOL "" FORCE)
set(SDL_EXAMPLES OFF CACHE BOOL "" FORCE)
set(SDL_OPENGL ON CACHE BOOL "" FORCE)
set(SDL_OPENGLES ON CACHE BOOL "" FORCE)
add_subdirectory(${TW05_SDL_DIR} ${CMAKE_BINARY_DIR}/third_party/SDL EXCLUDE_FROM_ALL)
set(TW05_SDL3_TARGET SDL3::SDL3-static)

# SDL3_net (zlib), referenced in place like SDL3: host TCP sockets for the EA
# Sports Online bridge (src/runtime/xonline_signin.cpp). Static, built
# against the SDL3 above.
set(TW05_SDL_NET_DIR "${TW05_MLB_ROOT}/third_party/SDL_net")
if(NOT EXISTS "${TW05_SDL_NET_DIR}/CMakeLists.txt")
    message(FATAL_ERROR "missing shared dependency: ${TW05_SDL_NET_DIR} (set TW05_MLB_ROOT)")
endif()
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
set(SDLNET_INSTALL OFF CACHE BOOL "" FORCE)
set(SDLNET_SAMPLES OFF CACHE BOOL "" FORCE)
add_subdirectory(${TW05_SDL_NET_DIR} ${CMAKE_BINARY_DIR}/third_party/SDL_net EXCLUDE_FROM_ALL)

# ---------------------------------------------------------------------------
# xboxrecomp toolkit (MIT + LGPL-2.1 in src/apu, src/nv2a). Separate static
# library targets; nothing from it is compiled into our sources.
# ---------------------------------------------------------------------------
set(XBOXRECOMP_BUILD_TESTS OFF CACHE BOOL "" FORCE)
if(ANDROID)
    set(XBOXRECOMP_BUILD_D3D8 OFF CACHE BOOL "" FORCE)
endif()
set(XBOXRECOMP_SDL3_TARGET ${TW05_SDL3_TARGET})
add_subdirectory(${TW05_XBOXRECOMP_DIR} ${CMAKE_BINARY_DIR}/third_party/xboxrecomp EXCLUDE_FROM_ALL)
set(XBOXRECOMP_INCLUDE ${TW05_XBOXRECOMP_DIR}/include)

# ---------------------------------------------------------------------------
# Lifted game code (recomp_gen/, generated, read-only).
# ---------------------------------------------------------------------------
file(GLOB TW05_RECOMP_GEN_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/recomp_gen/*.c)
if(NOT TW05_RECOMP_GEN_SOURCES)
    message(FATAL_ERROR "recomp_gen/ is empty: run the XboxRecomp lifter pipeline first")
endif()
add_library(tw05_recomp_gen STATIC ${TW05_RECOMP_GEN_SOURCES})
# Generated functions src/runtime wraps: src/runtime/gen_wraps.h renames the
# definition sub_X_gen in its own file and leaves every call on the wrapper
# of the same name. A re-lift that moves one fails the link loudly.
if(MSVC)
    set(TW05_GEN_WRAPS_FLAG "/FI${CMAKE_CURRENT_SOURCE_DIR}/src/runtime/gen_wraps.h")
else()
    set(TW05_GEN_WRAPS_FLAG -include "${CMAKE_CURRENT_SOURCE_DIR}/src/runtime/gen_wraps.h")
endif()
set_source_files_properties(
    ${CMAKE_CURRENT_SOURCE_DIR}/recomp_gen/recomp_0006.c
    ${CMAKE_CURRENT_SOURCE_DIR}/recomp_gen/recomp_0008.c
    ${CMAKE_CURRENT_SOURCE_DIR}/recomp_gen/recomp_0009.c
    ${CMAKE_CURRENT_SOURCE_DIR}/recomp_gen/recomp_0016.c
    ${CMAKE_CURRENT_SOURCE_DIR}/recomp_gen/recomp_0022.c
    ${CMAKE_CURRENT_SOURCE_DIR}/recomp_gen/recomp_0029.c
    ${CMAKE_CURRENT_SOURCE_DIR}/recomp_gen/recomp_0030.c
    ${CMAKE_CURRENT_SOURCE_DIR}/recomp_gen/recomp_0039.c
    ${CMAKE_CURRENT_SOURCE_DIR}/recomp_gen/recomp_0041.c
    ${CMAKE_CURRENT_SOURCE_DIR}/recomp_gen/recomp_0044.c
    ${CMAKE_CURRENT_SOURCE_DIR}/recomp_gen/recomp_0047.c
    ${CMAKE_CURRENT_SOURCE_DIR}/recomp_gen/recomp_0049.c
    PROPERTIES COMPILE_OPTIONS "${TW05_GEN_WRAPS_FLAG}"
    OBJECT_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/src/runtime/gen_wraps.h)
target_include_directories(tw05_recomp_gen PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/recomp_gen ${XBOXRECOMP_INCLUDE})
target_link_libraries(tw05_recomp_gen PRIVATE xbox_kernel)
if(MSVC)
    target_compile_options(tw05_recomp_gen PRIVATE /bigobj /W0)
else()
    target_compile_options(tw05_recomp_gen PRIVATE -w)
endif()

# ---------------------------------------------------------------------------
# Portable runtime (SDL3 + C++20 only). OBJECT library so its symbols take
# precedence over same-named toolkit library members (xinput_device.c).
# ---------------------------------------------------------------------------
add_library(tw05_runtime OBJECT
    src/runtime/input_sdl.cpp
    src/runtime/touch_pad.cpp
    src/runtime/vfs_io.cpp
    src/runtime/disc_setup.cpp
    src/runtime/prompt_icons.cpp
    src/runtime/tex_replace.cpp
    src/runtime/ui_upscale.cpp
    src/runtime/settings.cpp
    src/runtime/pc_menu.cpp
    src/runtime/xonline_signin.cpp
    src/runtime/save_sign.cpp
    src/runtime/xonline_offline.cpp
    src/runtime/title_glue.cpp
    src/runtime/rte_calendar.cpp
    src/runtime/recomp_hooks.cpp
    src/runtime/gfx_nv2a.cpp)
target_link_libraries(tw05_runtime PUBLIC ${TW05_SDL3_TARGET} SDL3_net::SDL3_net)
target_include_directories(tw05_runtime PRIVATE ${TW05_XBOXRECOMP_DIR}/src/kernel)

# ---------------------------------------------------------------------------
# Executable
# ---------------------------------------------------------------------------
if(ANDROID)
    add_library(tw2005 SHARED src/main.cpp $<TARGET_OBJECTS:tw05_runtime>)
    set_target_properties(tw2005 PROPERTIES OUTPUT_NAME main)
    target_link_libraries(tw2005 PRIVATE android log)
else()
    add_executable(tw2005 src/main.cpp $<TARGET_OBJECTS:tw05_runtime>)
endif()
target_compile_definitions(tw2005 PRIVATE
    TW05_DEFAULT_GUEST_LOCK=$<BOOL:${TW05_GUEST_LOCK}>
    TW05_DEFAULT_EXT_VMA=$<BOOL:${TW05_EXT_VMA}>)
if(WIN32)
    target_sources(tw2005 PRIVATE src/platform/fault_win32.cpp)
else()
    target_sources(tw2005 PRIVATE src/platform/fault_posix.cpp)
endif()
# Linux (glibc, x86_64): keep the program starting on older glibc releases
# (src/platform/glibc_compat.c).
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NOT ANDROID AND CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64")
    target_sources(tw2005 PRIVATE src/platform/glibc_compat.c)
    target_link_options(tw2005 PRIVATE
        -Wl,--wrap=asinf -Wl,--wrap=acosf -Wl,--wrap=log10f -Wl,--wrap=sqrtf -Wl,--wrap=atan2f)
endif()
target_link_libraries(tw2005 PRIVATE tw05_recomp_gen xboxrecomp SDL3_net::SDL3_net ${TW05_SDL3_TARGET})
if(WIN32)
    target_link_libraries(tw2005 PRIVATE d3d11 dxgi dxguid winmm dbghelp)
endif()
if(MSVC)
    target_compile_options(tw2005 PRIVATE /W4)
    target_compile_options(tw05_runtime PRIVATE /W4)
    target_compile_definitions(tw2005 PRIVATE _CRT_SECURE_NO_WARNINGS)
    target_compile_definitions(tw05_runtime PRIVATE _CRT_SECURE_NO_WARNINGS)
    target_link_options(tw2005 PRIVATE /LARGEADDRESSAWARE /MAP)
    # A window, no console beside it; started without one, the log goes to tw2005.log.
    target_link_options(tw2005 PRIVATE /SUBSYSTEM:WINDOWS /ENTRY:mainCRTStartup)
    set_property(DIRECTORY PROPERTY VS_STARTUP_PROJECT tw2005)
    set_target_properties(tw2005 PROPERTIES VS_DEBUGGER_WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
endif()
