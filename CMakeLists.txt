# The Top 2000 on the in-game radio wheel (vise-top2000.asi).
# Needs a VISE checkout for its headers: -DVISE_ROOT=<path>.
cmake_minimum_required(VERSION 3.24)
project(ViseTop2000 VERSION 1.0.0 LANGUAGES CXX)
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
    add_library(vise_top2000_asi MODULE
        src/plugin_entry.cpp src/live_player.cpp src/mp3_stream.cpp)
    target_include_directories(vise_top2000_asi PRIVATE
        "${VISE_ROOT}/sdk/include" "${VISE_ROOT}/core/include")
    target_compile_definitions(vise_top2000_asi PRIVATE UNICODE _UNICODE _WIN32_WINNT=0x0A00)
    set_target_properties(vise_top2000_asi PROPERTIES
        PREFIX "" OUTPUT_NAME "vise-top2000" SUFFIX ".asi")
    top2000_options(vise_top2000_asi)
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
        add_executable(top2000_drive tests/drive.cpp)
        target_include_directories(top2000_drive PRIVATE "${VISE_ROOT}/sdk/include")
        top2000_options(top2000_drive)
    endif()
endif()
