set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/bin")
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/bin")

add_subdirectory(winandsys)
add_subdirectory(libbionic-win)
add_subdirectory(winand_framework)
add_subdirectory(winand_runtime)

option(WINAND_FETCH_AOSP_PREBUILTS "Stage a locally supplied x86-64 AOSP system image" OFF)
if(WINAND_FETCH_AOSP_PREBUILTS)
    include(cmake/FetchAospPrebuilts.cmake)
    add_dependencies(winand_runtime aosp_prebuilts)
endif()

set(WINAND_GS_ELF "" CACHE FILEPATH "x86-64 ELF to analyze for guest GS translation")
if(WINAND_GS_ELF)
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    find_program(WINAND_GS_OBJDUMP NAMES llvm-objdump REQUIRED)
    add_custom_target(winand_guest_gs_plan
        COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/winand_runtime/tools/plan_guest_gs.py"
            "${WINAND_GS_ELF}"
            --cache "${CMAKE_CURRENT_BINARY_DIR}/translated"
            --objdump "${WINAND_GS_OBJDUMP}"
        VERBATIM)
    add_dependencies(winand_art_bridge winand_guest_gs_plan)
    add_test(NAME winand_runtime.guest_gs_plan
        COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/winand_runtime/tests/guest_gs_plan_tests.py"
            "${CMAKE_CURRENT_SOURCE_DIR}/winand_runtime/tools/plan_guest_gs.py")
endif()
