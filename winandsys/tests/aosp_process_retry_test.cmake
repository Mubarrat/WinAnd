cmake_minimum_required(VERSION 3.24)

if(NOT DEFINED TEST_ROOT)
    message(FATAL_ERROR "TEST_ROOT is required")
endif()
get_filename_component(TEST_ROOT "${TEST_ROOT}" ABSOLUTE)
file(MAKE_DIRECTORY "${TEST_ROOT}")
file(REMOVE "${TEST_ROOT}/attempted")
set(fixture "${TEST_ROOT}/retry-once.cmd")
file(WRITE "${fixture}"
    "@echo off\r\nif exist \"${TEST_ROOT}\\attempted\" exit /b 0\r\necho retry>\"${TEST_ROOT}\\attempted\"\r\nexit /b 3221225794\r\n")

include("${CMAKE_CURRENT_LIST_DIR}/../cmake/AospProcessRetry.cmake")
winand_execute_with_dll_init_retry("simulated EROFS startup" "${TEST_ROOT}"
    cmd.exe /d /c "${fixture}")

if(NOT EXISTS "${TEST_ROOT}/attempted")
    message(FATAL_ERROR "The retry fixture did not run")
endif()
message(STATUS "AOSP process retry test passed")
