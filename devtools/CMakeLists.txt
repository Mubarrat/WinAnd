add_executable(winand_devtools_tests tests/launch_log_tests.cpp src/launch_log.cpp)
winand_apply_defaults(winand_devtools_tests)
target_include_directories(winand_devtools_tests PRIVATE include)
target_link_libraries(winand_devtools_tests PRIVATE winand_common)
add_test(NAME winand_devtools.launch_log COMMAND winand_devtools_tests)

add_executable(winand_devtools_adapter protocol/main.cpp protocol/dap_adapter.cpp protocol/jdwp.cpp src/launch_log.cpp src/live_capture.cpp)
winand_apply_defaults(winand_devtools_adapter)
target_include_directories(winand_devtools_adapter PRIVATE include)
target_link_libraries(winand_devtools_adapter PRIVATE winand_common ws2_32)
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

find_package(Python3 REQUIRED COMPONENTS Interpreter)
add_executable(winand_devtools_diagnostic_fixture tests/diagnostic_fixture.cpp)
winand_apply_defaults(winand_devtools_diagnostic_fixture)
target_compile_options(winand_devtools_diagnostic_fixture PRIVATE /Zi /Od)
target_link_options(winand_devtools_diagnostic_fixture PRIVATE /DEBUG)
add_test(NAME winand_devtools.dap_session COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/dap_session.py"
    "$<TARGET_FILE:winand_devtools_adapter>" "$<TARGET_FILE:winand_devtools_diagnostic_fixture>")
set_tests_properties(winand_devtools.dap_session PROPERTIES TIMEOUT 20)

add_test(NAME winand_devtools.native_stdio COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/dap_session.py"
    "$<TARGET_FILE:winand_devtools_adapter>" "$<TARGET_FILE:winand_devtools_diagnostic_fixture>" --native)
add_test(NAME winand_devtools.native_tcp COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/dap_session.py"
    "$<TARGET_FILE:winand_devtools_adapter>" "$<TARGET_FILE:winand_devtools_diagnostic_fixture>" --native --tcp)
set_tests_properties(winand_devtools.native_stdio winand_devtools.native_tcp PROPERTIES TIMEOUT 30)

add_test(NAME winand_devtools.stop_stdio COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/dap_session.py"
    "$<TARGET_FILE:winand_devtools_adapter>" "$<TARGET_FILE:winand_devtools_diagnostic_fixture>" --stop)
add_test(NAME winand_devtools.stop_tcp COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/dap_session.py"
    "$<TARGET_FILE:winand_devtools_adapter>" "$<TARGET_FILE:winand_devtools_diagnostic_fixture>" --stop --tcp)
set_tests_properties(winand_devtools.stop_stdio winand_devtools.stop_tcp PROPERTIES TIMEOUT 20)
