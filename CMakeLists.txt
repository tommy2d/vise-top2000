# The Top 2000 on the in-game radio wheel (vise-top2000.asi).
# Needs a VISE checkout for its headers: -DVISE_ROOT=<path>.
cmake_minimum_required(VERSION 3.24)
project(ViseTop2000 VERSION 2.4.0 LANGUAGES C CXX)
include(CTest)

set(VISE_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/VISE" CACHE PATH "VISE source tree")
get_filename_component(VISE_ROOT "${VISE_ROOT}" ABSOLUTE)
if(WIN32 AND NOT EXISTS "${VISE_ROOT}/sdk/include/vise.hpp")
    message(FATAL_ERROR "No VISE source tree at '${VISE_ROOT}'. Pass -DVISE_ROOT=<path to a VISE checkout>.")
endif()

function(top2000_options target)
    target_compile_features(${target} PRIVATE cxx_std_20)
    set_target_properties(${target} PROPERTIES CXX_EXTENSIONS OFF)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4 /WX /permissive- /utf-8)
        set_property(TARGET ${target} PROPERTY
            MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic -Werror)
    endif()
    if(MINGW)
        target_link_options(${target} PRIVATE -static)
    endif()
endfunction()

if(WIN32)
    add_library(top2000_minhook STATIC
        third_party/minhook/src/buffer.c third_party/minhook/src/hook.c
        third_party/minhook/src/trampoline.c third_party/minhook/src/hde/hde64.c)
    target_include_directories(top2000_minhook PUBLIC third_party/minhook/include)
    set_property(TARGET top2000_minhook PROPERTY
        MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

    add_library(vise_top2000_asi MODULE
        src/plugin_entry.cpp src/live_player.cpp src/mp3_stream.cpp src/chart_client.cpp
        src/panel.cpp src/panel_window.cpp src/cover.cpp
        src/native_station.cpp src/game_memory.cpp)
    target_link_libraries(vise_top2000_asi PRIVATE top2000_minhook gdiplus gdi32 user32)
    target_include_directories(vise_top2000_asi PRIVATE
        "${VISE_ROOT}/sdk/include" "${VISE_ROOT}/core/include")
    target_compile_definitions(vise_top2000_asi PRIVATE UNICODE _UNICODE _WIN32_WINNT=0x0A00)
    set_target_properties(vise_top2000_asi PROPERTIES
        PREFIX "" OUTPUT_NAME "vise-top2000" SUFFIX ".asi")
    top2000_options(vise_top2000_asi)
    if(MSVC)
        # C4324, padding for alignment: std::optional of the 16-byte aligned types in VISE's headers.
        target_compile_options(vise_top2000_asi PRIVATE /wd4324)
    endif()

    # The live video on the televisions in the game; a file of its own, so that it can be left out.
    add_library(vise_top2000_tv_asi MODULE
        src/tv/tv_plugin.cpp src/tv/tv_screen.cpp src/tv/video_player.cpp src/tv/decoder.cpp)
    target_link_libraries(vise_top2000_tv_asi PRIVATE top2000_minhook mfuuid user32)
    target_include_directories(vise_top2000_tv_asi PRIVATE src
        "${VISE_ROOT}/sdk/include" "${VISE_ROOT}/core/include")
    target_compile_definitions(vise_top2000_tv_asi PRIVATE UNICODE _UNICODE _WIN32_WINNT=0x0A00)
    set_target_properties(vise_top2000_tv_asi PROPERTIES
        PREFIX "" OUTPUT_NAME "vise-top2000-tv" SUFFIX ".asi")
    top2000_options(vise_top2000_tv_asi)
    if(MSVC)
        target_compile_options(vise_top2000_tv_asi PRIVATE /wd4324)
    endif()
endif()

if(BUILD_TESTING)
    add_executable(vise_top2000_tests tests/unit_tests.cpp src/mp3_stream.cpp)
    target_include_directories(vise_top2000_tests PRIVATE src)
    top2000_options(vise_top2000_tests)
    add_test(NAME vise.offline.top2000_unit COMMAND vise_top2000_tests)

    if(WIN32)
        # Not a CTest: needs an MP3 stream to listen to. See README.md.
        add_library(top2000_fake_core SHARED tests/fake_core.cpp)
        target_include_directories(top2000_fake_core PRIVATE
            "${VISE_ROOT}/sdk/include" "${VISE_ROOT}/core/include")
        set_target_properties(top2000_fake_core PROPERTIES PREFIX "" OUTPUT_NAME "vise_core")
        top2000_options(top2000_fake_core)
        add_executable(top2000_drive tests/drive.cpp tests/fake_game.cpp)
        target_include_directories(top2000_drive PRIVATE "${VISE_ROOT}/sdk/include")
        target_compile_definitions(top2000_drive PRIVATE NOMINMAX _CRT_SECURE_NO_WARNINGS)
        target_link_libraries(top2000_drive PRIVATE gdi32 user32)
        top2000_options(top2000_drive)
        # The same for the television: draws with Direct3D 12 as the game would.
        add_executable(top2000_tv_drive tests/tv_drive.cpp)
        target_include_directories(top2000_tv_drive PRIVATE src "${VISE_ROOT}/sdk/include")
        target_compile_definitions(top2000_tv_drive PRIVATE UNICODE _UNICODE NOMINMAX _CRT_SECURE_NO_WARNINGS)
        target_link_libraries(top2000_tv_drive PRIVATE d3d12 user32)
        top2000_options(top2000_tv_drive)
    endif()
endif()
