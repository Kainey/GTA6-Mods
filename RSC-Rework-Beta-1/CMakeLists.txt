cmake_minimum_required(VERSION 3.24)
project(RelativeSpeedCrumpleRework LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
# Runtime built into the .asi: players need no Visual Studio files, whatever the configuration.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded")

# The VISE SDK is found by itself if a "VISE-SDK" folder sits in this folder or in one of the
# two folders above it. Otherwise set the VISE_SDK_ROOT environment variable to its path.
find_path(VISE_SDK_INCLUDE vise.h
    HINTS "${VISE_SDK_ROOT}/include"
          "$ENV{VISE_SDK_ROOT}/include"
          "${CMAKE_CURRENT_SOURCE_DIR}/VISE-SDK/include"
          "${CMAKE_CURRENT_SOURCE_DIR}/../VISE-SDK/include"
          "${CMAKE_CURRENT_SOURCE_DIR}/../../VISE-SDK/include"
    NO_DEFAULT_PATH)
if(NOT VISE_SDK_INCLUDE)
    message(FATAL_ERROR "VISE SDK not found: put the VISE-SDK folder next to this one, or set VISE_SDK_ROOT.")
endif()

add_library(RelativeSpeedCrumpleRework MODULE RelativeSpeedCrumpleRework.cpp)
target_include_directories(RelativeSpeedCrumpleRework PRIVATE "${VISE_SDK_INCLUDE}")
target_link_libraries(RelativeSpeedCrumpleRework PRIVATE psapi)
set_target_properties(RelativeSpeedCrumpleRework PROPERTIES PREFIX "" SUFFIX ".asi")

# Debug options of the ini (crash log, windows, markers, wheel keys): off in the public version.
option(CRUMPLE_DEBUG_TOOLS "Build with the debug options" OFF)
if(CRUMPLE_DEBUG_TOOLS)
    target_compile_definitions(RelativeSpeedCrumpleRework PRIVATE CRUMPLE_DEBUG_TOOLS=1)
endif()
