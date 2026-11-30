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

find_package(Python3 REQUIRED COMPONENTS Interpreter)
add_executable(winand_devtools_diagnostic_fixture tests/diagnostic_fixture.cpp)
winand_apply_defaults(winand_devtools_diagnostic_fixture)
add_test(NAME winand_devtools.dap_session COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/dap_session.py"
    "$<TARGET_FILE:winand_devtools_adapter>" "$<TARGET_FILE:winand_devtools_diagnostic_fixture>")
set_tests_properties(winand_devtools.dap_session PROPERTIES TIMEOUT 20)
