cmake_minimum_required(VERSION 3.24)

# Preparation and runtime code must remain native C++. Reject Python source
# anywhere in the checked-in code trees, while excluding generated build files.
file(GLOB_RECURSE winand_python_sources CONFIGURE_DEPENDS
    "${CMAKE_SOURCE_DIR}/*.py")
set(winand_forbidden_python_sources "")
file(REAL_PATH "${CMAKE_BINARY_DIR}" binary_real)
file(REAL_PATH "${CMAKE_SOURCE_DIR}" source_root_real)
set(winand_generated_roots "")
if(NOT binary_real STREQUAL source_root_real)
    list(APPEND winand_generated_roots "${binary_real}")
endif()
if(EXISTS "${CMAKE_SOURCE_DIR}/build")
    file(REAL_PATH "${CMAKE_SOURCE_DIR}/build" source_build_real)
    list(APPEND winand_generated_roots "${source_build_real}")
endif()
foreach(source IN LISTS winand_python_sources)
    file(REAL_PATH "${source}" source_real)
    string(TOLOWER "${source_real}" source_lower)
    set(source_is_generated FALSE)
    foreach(generated_root IN LISTS winand_generated_roots)
        string(TOLOWER "${generated_root}/" generated_prefix)
        string(FIND "${source_lower}" "${generated_prefix}" generated_prefix_position)
        if(generated_prefix_position EQUAL 0)
            set(source_is_generated TRUE)
            break()
        endif()
    endforeach()
    if(NOT source_is_generated)
        list(APPEND winand_forbidden_python_sources "${source}")
    endif()
endforeach()
if(winand_forbidden_python_sources)
    message(FATAL_ERROR
        "Python source is prohibited in WinAnd CMake builds: ${winand_forbidden_python_sources}")
endif()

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

include(FetchContent)
FetchContent_Declare(
    cw32
    GIT_REPOSITORY https://github.com/Mubarrat/cw32.git
    GIT_TAG 56c1052f7471b63be2b28280baf19cc0e0a08c6d
    GIT_SHALLOW FALSE
)
set(CW32_BUILD_TESTS ON CACHE BOOL "Build cw32 compile-time interface tests" FORCE)
FetchContent_MakeAvailable(cw32)

add_subdirectory(common)
add_subdirectory(winand)
add_subdirectory(winandsys)

if(WINAND_BUILD_DEVTOOLS)
    add_subdirectory(devtools)
endif()
