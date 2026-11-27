set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/bin")
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/bin")

add_subdirectory(winandsys)
add_subdirectory(libbionic-win)
add_subdirectory(winand_framework)
add_subdirectory(winand_runtime)

option(WINAND_FETCH_AOSP_PREBUILTS "Fetch and stage Google's Android 17 x86-64 SDK image" OFF)
if(WINAND_FETCH_AOSP_PREBUILTS)
    include(cmake/FetchAospPrebuilts.cmake)
    add_dependencies(winand_runtime aosp_prebuilts)
endif()
