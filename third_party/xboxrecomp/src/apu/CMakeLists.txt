# MCPX APU Emulation Library
# Extracted from xemu (https://github.com/xemu-project/xemu)
#
# Voice Processor (VP): ADPCM/PCM decode, sample mixing, envelopes, filters
# Global Processor (GP): Stub - effects bypass
# Encode Processor (EP): Stub - direct mixbin passthrough

add_library(xbox_apu STATIC
    apu_core.c
    apu_vp.c
    apu_dsp.c
    apu_mmio_hook.c
    apu_xaudio2.c
    apu_sdl3.c
    apu_wav.c
)

target_include_directories(xbox_apu PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})

# qemu_shim.h lives in nv2a/ - shared QEMU type abstraction
target_include_directories(xbox_apu PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../nv2a
)

if(MSVC)
    target_compile_options(xbox_apu PRIVATE
        /W3
        /wd4244  # conversion warnings (float/double/int)
        /wd4146  # unary minus on unsigned
        /wd4267  # size_t to int conversion
    )
    target_compile_definitions(xbox_apu PRIVATE
        _CRT_SECURE_NO_WARNINGS
        _USE_MATH_DEFINES
    )
endif()

# Device backend. SDL3 (apu_sdl3.c) is the one audio path on every host;
# XAUDIO2 (apu_xaudio2.c) remains selectable on Windows. XBOXRECOMP_SDL3_TARGET
# is resolved in the toolkit's top-level CMakeLists.txt.
if(NOT WIN32 OR NOT XBOXRECOMP_APU_BACKEND STREQUAL "XAUDIO2")
    target_compile_definitions(xbox_apu PRIVATE XBOXRECOMP_APU_SDL3=1)
    target_link_libraries(xbox_apu PRIVATE ${XBOXRECOMP_SDL3_TARGET})
endif()

if(WIN32)
    # winmm: waveOut fallback in apu_core.c. xaudio2_8 for XAudio2Create,
    # which apu_xaudio2.c calls directly when that backend is selected.
    target_link_libraries(xbox_apu PRIVATE platform kernel32 winmm ole32)
    if(XBOXRECOMP_APU_BACKEND STREQUAL "XAUDIO2")
        target_link_libraries(xbox_apu PRIVATE xaudio2_8)
    endif()
else()
    # POSIX (macOS, Linux, Android): platform layer (Win32 primitives on
    # POSIX) and libm
    target_link_libraries(xbox_apu PRIVATE platform m)
endif()
