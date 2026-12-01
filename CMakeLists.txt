cmake_minimum_required(VERSION 3.24)
project(WinAnd VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Global archive directory: ALL static .lib and DLL import .lib files land in build/.../lib/
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib")

enable_testing()

list(APPEND CMAKE_MODULE_PATH "${CMAKE_SOURCE_DIR}/cmake")
include(WinAndDefaults)

option(WINAND_BUILD_DEVTOOLS "Build the optional Developer Tools executable" ON)

add_subdirectory(common)
add_subdirectory(winand)
add_subdirectory(winandsys)

if(WINAND_BUILD_DEVTOOLS)
    add_subdirectory(devtools)
endif()
