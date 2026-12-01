add_executable(winand_devtools_tests tests/launch_log_tests.cpp src/launch_log.cpp)
winand_apply_defaults(winand_devtools_tests)
target_include_directories(winand_devtools_tests PRIVATE include)
target_link_libraries(winand_devtools_tests PRIVATE winand_common)
add_test(NAME winand_devtools.launch_log COMMAND winand_devtools_tests)

add_library(winand_devtools_inspection STATIC inspection/process_inspector.cpp profiler/process_profiler.cpp debugger/debug_values.cpp)
winand_apply_defaults(winand_devtools_inspection)
target_include_directories(winand_devtools_inspection PUBLIC inspection profiler debugger)
target_link_libraries(winand_devtools_inspection PUBLIC winand_common psapi user32)

add_executable(winand_devtools_inspect inspection/main.cpp)
winand_apply_defaults(winand_devtools_inspect)
target_link_libraries(winand_devtools_inspect PRIVATE winand_devtools_inspection)
set_target_properties(winand_devtools_inspect PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/bin")

add_executable(winand_devtools_adapter
    protocol/main.cpp protocol/dap_adapter.cpp protocol/dap_framing.cpp protocol/dap_transport.cpp protocol/jdwp.cpp
    debugger/debug_session.cpp debugger/diagnostic_session.cpp
    debugger/native_memory.cpp debugger/native_disassembly.cpp
    symbols/pdb_symbols.cpp symbols/pdb_locations.cpp symbols/elf_symbols.cpp symbols/guest_modules.cpp variables/native_variables.cpp variables/java_variables.cpp src/launch_log.cpp src/live_capture.cpp)
winand_apply_defaults(winand_devtools_adapter)
target_include_directories(winand_devtools_adapter PRIVATE include protocol debugger symbols variables)
target_link_libraries(winand_devtools_adapter PRIVATE winand_common winand_devtools_inspection ws2_32 iphlpapi dbghelp bcrypt)
set_target_properties(winand_devtools_adapter PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/bin")

find_program(WINAND_CLANG_CL NAMES clang-cl HINTS "$ENV{VCINSTALLDIR}/Tools/Llvm/x64/bin")
get_filename_component(winand_llvm_bin "${WINAND_CLANG_CL}" DIRECTORY)
find_file(WINAND_LLVM_DECODER NAMES LLVM-C.dll HINTS "${winand_llvm_bin}")
if(WINAND_LLVM_DECODER)
    add_custom_target(winand_devtools_decoder ALL
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/bin"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "${WINAND_LLVM_DECODER}" "${CMAKE_CURRENT_BINARY_DIR}/bin/LLVM-C.dll"
        VERBATIM)
    add_dependencies(winand_devtools_adapter winand_devtools_decoder)
endif()

add_executable(winand_devtools_dap_tests tests/dap_session_tests.cpp)
winand_apply_defaults(winand_devtools_dap_tests)
target_link_libraries(winand_devtools_dap_tests PRIVATE winand_common ws2_32)
add_dependencies(winand_devtools_dap_tests winand_devtools_adapter)

function(winand_devtools_fixture target source)
    add_executable(${target} ${source})
    winand_apply_defaults(${target})
    target_compile_options(${target} PRIVATE /Zi /Od)
    target_link_options(${target} PRIVATE /DEBUG:FULL /OPT:NOICF /OPT:NOREF)
    add_dependencies(winand_devtools_dap_tests ${target})
endfunction()
winand_devtools_fixture(winand_devtools_diagnostic_fixture tests/diagnostic_fixture.cpp)
winand_devtools_fixture(winand_devtools_native_step_fixture tests/native_step_fixture.cpp)
winand_devtools_fixture(winand_devtools_native_exception_fixture tests/native_exception_fixture.cpp)
winand_devtools_fixture(winand_devtools_native_inspection_fixture tests/native_inspection_fixture.cpp)
winand_devtools_fixture(winand_devtools_native_attach_fixture tests/native_attach_fixture.cpp)

function(winand_dap_test name fixture)
    add_test(NAME winand_devtools.${name} COMMAND winand_devtools_dap_tests
        "$<TARGET_FILE:winand_devtools_adapter>" "$<TARGET_FILE:${fixture}>" ${ARGN})
    set_tests_properties(winand_devtools.${name} PROPERTIES TIMEOUT 60)
endfunction()
set(diagnostic_source "${CMAKE_CURRENT_SOURCE_DIR}/tests/diagnostic_fixture.cpp")
set(step_source "${CMAKE_CURRENT_SOURCE_DIR}/tests/native_step_fixture.cpp")
winand_dap_test(dap_session winand_devtools_diagnostic_fixture)
foreach(transport IN ITEMS stdio tcp)
    set(transport_args)
    if(transport STREQUAL "tcp")
        list(APPEND transport_args --tcp)
    endif()
    winand_dap_test(native_${transport} winand_devtools_diagnostic_fixture --native --source "${diagnostic_source}" ${transport_args})
    winand_dap_test(stop_${transport} winand_devtools_diagnostic_fixture --stop ${transport_args})
    winand_dap_test(restart_${transport} winand_devtools_diagnostic_fixture --restart ${transport_args})
    winand_dap_test(attach_${transport} winand_devtools_native_attach_fixture --attach ${transport_args})
    winand_dap_test(source_step_${transport} winand_devtools_native_step_fixture --source-step --source "${step_source}" ${transport_args})
    winand_dap_test(source_checksum_${transport} winand_devtools_native_step_fixture --source-checksum --source "${step_source}" ${transport_args})
    winand_dap_test(inspection_${transport} winand_devtools_native_inspection_fixture --inspection --source "${CMAKE_CURRENT_SOURCE_DIR}/tests/native_inspection_fixture.cpp" ${transport_args})
    winand_dap_test(exception_${transport} winand_devtools_native_exception_fixture --exception ${transport_args})
    winand_dap_test(jdwp_${transport} winand_devtools_diagnostic_fixture --jdwp ${transport_args})
endforeach()

# Compile all typed protocol commands even when a JDK is not installed.
add_library(winand_devtools_jdwp_typed_checks OBJECT tests/jdwp_typed_compile.cpp)
winand_apply_defaults(winand_devtools_jdwp_typed_checks)
target_include_directories(winand_devtools_jdwp_typed_checks PRIVATE protocol)
target_link_libraries(winand_devtools_jdwp_typed_checks PRIVATE winand_common)

# Optional real-VM regression. Java sources are debuggee fixtures; the test runner is C++.
find_package(Java QUIET COMPONENTS Runtime Development)
if(Java_FOUND)
    set(java_classes "${CMAKE_CURRENT_BINARY_DIR}/jdwp-test-classes")
    add_custom_command(OUTPUT "${java_classes}/Demo.class" "${java_classes}/ExceptionDemo.class"
        BYPRODUCTS "${java_classes}/ExceptionDemo$Parent.class" "${java_classes}/ExceptionDemo$Item.class"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${java_classes}"
        COMMAND "${Java_JAVAC_EXECUTABLE}" -g -d "${java_classes}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/Demo.java" "${CMAKE_CURRENT_SOURCE_DIR}/tests/ExceptionDemo.java"
        DEPENDS tests/Demo.java tests/ExceptionDemo.java VERBATIM)
    add_custom_target(winand_devtools_java_fixtures DEPENDS "${java_classes}/Demo.class" "${java_classes}/ExceptionDemo.class")
    add_executable(winand_devtools_jdwp_live_tests tests/jdwp_live_tests.cpp protocol/jdwp.cpp variables/java_variables.cpp debugger/debug_values.cpp)
    winand_apply_defaults(winand_devtools_jdwp_live_tests)
    target_include_directories(winand_devtools_jdwp_live_tests PRIVATE protocol debugger)
    target_link_libraries(winand_devtools_jdwp_live_tests PRIVATE winand_common ws2_32 iphlpapi)
    add_dependencies(winand_devtools_jdwp_live_tests winand_devtools_java_fixtures winand_devtools_jdwp_typed_checks)
    add_test(NAME winand_devtools.jdwp_live COMMAND winand_devtools_jdwp_live_tests "${Java_JAVA_EXECUTABLE}" "${java_classes}")
    set_tests_properties(winand_devtools.jdwp_live PROPERTIES TIMEOUT 90)
endif()

# Supply a packaged WinAnd application and staged ART installation to run this test.
set(WINAND_ART_TEST_PROGRAM "" CACHE FILEPATH "Packaged WinAnd executable for ART debugger integration testing")
if(WINAND_ART_TEST_PROGRAM)
    add_test(NAME winand_devtools.art_startup COMMAND winand_devtools_dap_tests
        "$<TARGET_FILE:winand_devtools_adapter>" "${WINAND_ART_TEST_PROGRAM}" --art)
    set_tests_properties(winand_devtools.art_startup PROPERTIES TIMEOUT 120)
endif()

add_executable(winand_devtools_core_tests tests/debugger_core_tests.cpp
    protocol/dap_framing.cpp debugger/debug_values.cpp symbols/elf_symbols.cpp)
winand_apply_defaults(winand_devtools_core_tests)
target_include_directories(winand_devtools_core_tests PRIVATE protocol debugger symbols)
target_link_libraries(winand_devtools_core_tests PRIVATE winand_common)
add_test(NAME winand_devtools.debugger_core COMMAND winand_devtools_core_tests)

add_executable(winand_devtools_pdb_locations_tests tests/pdb_locations_tests.cpp symbols/pdb_locations.cpp)
winand_apply_defaults(winand_devtools_pdb_locations_tests)
target_include_directories(winand_devtools_pdb_locations_tests PRIVATE symbols)
add_dependencies(winand_devtools_pdb_locations_tests winand_devtools_native_step_fixture)
add_test(NAME winand_devtools.pdb_locations COMMAND winand_devtools_pdb_locations_tests
    "$<TARGET_FILE:winand_devtools_native_step_fixture>" "$<TARGET_PDB_FILE:winand_devtools_native_step_fixture>")
set_tests_properties(winand_devtools.pdb_locations PROPERTIES TIMEOUT 30)

add_executable(winand_devtools_inspection_core_tests tests/inspection_core_tests.cpp debugger/debug_values.cpp)
winand_apply_defaults(winand_devtools_inspection_core_tests)
target_include_directories(winand_devtools_inspection_core_tests PRIVATE symbols variables debugger)
add_test(NAME winand_devtools.inspection_core COMMAND winand_devtools_inspection_core_tests)

add_executable(winand_devtools_inspection_windows_tests tests/inspection_windows_tests.cpp)
winand_apply_defaults(winand_devtools_inspection_windows_tests)
target_link_libraries(winand_devtools_inspection_windows_tests PRIVATE winand_devtools_inspection)
add_test(NAME winand_devtools.inspection_windows COMMAND winand_devtools_inspection_windows_tests)
set_tests_properties(winand_devtools.inspection_windows PROPERTIES TIMEOUT 30)
