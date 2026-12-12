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

# The production adapter has exactly one native owner (LLDB) and the
# original WinAnd JDWP implementation. No DbgHelp/legacy native debug loop.
add_executable(winand_devtools_adapter
    protocol/main.cpp backends/lldb_session.cpp backends/managed_session.cpp backends/jadx_source_index.cpp
    protocol/dap_framing.cpp protocol/dap_transport.cpp protocol/jdwp.cpp variables/java_variables.cpp)
winand_apply_defaults(winand_devtools_adapter)
target_include_directories(winand_devtools_adapter PRIVATE protocol debugger symbols backends)
target_link_libraries(winand_devtools_adapter PRIVATE winand_common winand_devtools_inspection ws2_32 iphlpapi)
set_target_properties(winand_devtools_adapter PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/bin")
include(cmake/DebugDependencies.cmake)

add_executable(winand_devtools_dap_tests tests/dap_session_tests.cpp)
winand_apply_defaults(winand_devtools_dap_tests)
target_link_libraries(winand_devtools_dap_tests PRIVATE winand_common ws2_32 user32 gdi32)
add_dependencies(winand_devtools_dap_tests winand_devtools_adapter)

function(winand_devtools_fixture target source)
    add_executable(${target} ${source})
    winand_apply_defaults(${target})
    if(MSVC)
        target_compile_options(${target} PRIVATE /Zi /Od)
        target_link_options(${target} PRIVATE /DEBUG:FULL /OPT:NOICF /OPT:NOREF)
    else()
        target_compile_options(${target} PRIVATE -g -O0)
        target_link_options(${target} PRIVATE -g)
    endif()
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
# The legacy diagnostic/native DAP fixtures remain in the test source for
# migration. Only tests exercising the new public endpoint are registered.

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
    add_executable(winand_devtools_managed_live_tests tests/managed_live_tests.cpp
        backends/managed_session.cpp backends/jadx_source_index.cpp protocol/jdwp.cpp variables/java_variables.cpp debugger/debug_values.cpp)
    winand_apply_defaults(winand_devtools_managed_live_tests)
    target_include_directories(winand_devtools_managed_live_tests PRIVATE protocol debugger symbols backends)
    target_link_libraries(winand_devtools_managed_live_tests PRIVATE winand_common ws2_32 iphlpapi)
    add_dependencies(winand_devtools_managed_live_tests winand_devtools_java_fixtures)
    add_test(NAME winand_devtools.managed_live COMMAND winand_devtools_managed_live_tests
        "${Java_JAVA_EXECUTABLE}" "${java_classes}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/Demo.java")
    set_tests_properties(winand_devtools.managed_live PROPERTIES TIMEOUT 90)

endif()

# Supply a packaged WinAnd application and staged ART installation to run this test.
set(WINAND_ART_TEST_PROGRAM "" CACHE FILEPATH "Packaged WinAnd executable for ART debugger integration testing")
if(WINAND_ART_TEST_PROGRAM)
    add_test(NAME winand_devtools.art_startup COMMAND winand_devtools_dap_tests
        "$<TARGET_FILE:winand_devtools_adapter>" "${WINAND_ART_TEST_PROGRAM}" --mixed-art)
    set_tests_properties(winand_devtools.art_startup PROPERTIES TIMEOUT 120)
    add_test(NAME winand_devtools.art_first_frame COMMAND winand_devtools_dap_tests
        "$<TARGET_FILE:winand_devtools_adapter>" "${WINAND_ART_TEST_PROGRAM}"
        --wait-event app.frame.rendered)
    set_tests_properties(winand_devtools.art_first_frame PROPERTIES TIMEOUT 180)
    add_test(NAME winand_devtools.art_jit_execution COMMAND winand_devtools_dap_tests
        "$<TARGET_FILE:winand_devtools_adapter>" "${WINAND_ART_TEST_PROGRAM}"
        --wait-event app.jit.method.executed)
    set_tests_properties(winand_devtools.art_jit_execution PROPERTIES TIMEOUT 180
        ENVIRONMENT "WINAND_SERVICE_RUNTIME=${CMAKE_BINARY_DIR}/winandsys/bin;WINAND_ART_TEST_TIMEOUT_SECONDS=90")
    add_test(NAME winand_devtools.art_aot_first_frame COMMAND winand_devtools_dap_tests
        "$<TARGET_FILE:winand_devtools_adapter>" "${WINAND_ART_TEST_PROGRAM}"
        --wait-event app.frame.rendered.aot)
    set_tests_properties(winand_devtools.art_aot_first_frame PROPERTIES TIMEOUT 360)
    add_test(NAME winand_devtools.art_interaction COMMAND winand_devtools_dap_tests
        "$<TARGET_FILE:winand_devtools_adapter>" "${WINAND_ART_TEST_PROGRAM}"
        --breezy-interaction)
    set_tests_properties(winand_devtools.art_interaction PROPERTIES TIMEOUT 300
        ENVIRONMENT "WINAND_ART_TEST_POST_CLICK=1;WINAND_APP_CONFIG=${CMAKE_CURRENT_SOURCE_DIR}/../winandsys/winand_runtime/tests/breezy_software_config.json;WINAND_SERVICE_RUNTIME=${CMAKE_BINARY_DIR}/winandsys/bin")
    if(WINAND_ANGLE_PACKAGE_ROOT)
        add_test(NAME winand_devtools.art_hwui_interaction COMMAND winand_devtools_dap_tests
            "$<TARGET_FILE:winand_devtools_adapter>" "${WINAND_ART_TEST_PROGRAM}"
            --breezy-hwui-interaction)
        set_tests_properties(winand_devtools.art_hwui_interaction PROPERTIES TIMEOUT 180
            ENVIRONMENT "WINAND_ART_TEST_POST_CLICK=1;WINAND_HWUI=1;WINAND_SERVICE_RUNTIME=${CMAKE_BINARY_DIR}/winandsys/bin")
        add_test(NAME winand_devtools.art_hwui_resize COMMAND winand_devtools_dap_tests
            "$<TARGET_FILE:winand_devtools_adapter>" "${WINAND_ART_TEST_PROGRAM}"
            --breezy-hwui-resize)
        set_tests_properties(winand_devtools.art_hwui_resize PROPERTIES TIMEOUT 180
            ENVIRONMENT "WINAND_HWUI=1;WINAND_SERVICE_RUNTIME=${CMAKE_BINARY_DIR}/winandsys/bin")
    endif()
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
add_dependencies(winand_devtools_pdb_locations_tests winand_devtools_native_step_fixture winand_devtools_native_inspection_fixture)
add_test(NAME winand_devtools.pdb_locations COMMAND winand_devtools_pdb_locations_tests
    "$<TARGET_FILE:winand_devtools_native_step_fixture>" "$<TARGET_PDB_FILE:winand_devtools_native_step_fixture>")
add_test(NAME winand_devtools.pdb_types COMMAND winand_devtools_pdb_locations_tests
    "$<TARGET_FILE:winand_devtools_native_inspection_fixture>" "$<TARGET_PDB_FILE:winand_devtools_native_inspection_fixture>" --aggregate)
set_tests_properties(winand_devtools.pdb_locations winand_devtools.pdb_types PROPERTIES TIMEOUT 30)
add_test(NAME winand_devtools.adapter_version COMMAND winand_devtools_adapter --version)
set_tests_properties(winand_devtools.adapter_version PROPERTIES PASS_REGULAR_EXPRESSION "winand-devtools-adapter protocol=4")

add_executable(winand_devtools_inspection_core_tests tests/inspection_core_tests.cpp debugger/debug_values.cpp)
winand_apply_defaults(winand_devtools_inspection_core_tests)
target_include_directories(winand_devtools_inspection_core_tests PRIVATE symbols variables debugger)
add_test(NAME winand_devtools.inspection_core COMMAND winand_devtools_inspection_core_tests)

add_executable(winand_devtools_inspection_windows_tests tests/inspection_windows_tests.cpp)
winand_apply_defaults(winand_devtools_inspection_windows_tests)
target_link_libraries(winand_devtools_inspection_windows_tests PRIVATE winand_devtools_inspection)
add_test(NAME winand_devtools.inspection_windows COMMAND winand_devtools_inspection_windows_tests)
set_tests_properties(winand_devtools.inspection_windows PROPERTIES TIMEOUT 30)

# The extension backend configuration can be tested without a VS Code host.
find_program(WINAND_DEVTOOLS_NODE NAMES node)
if(WINAND_DEVTOOLS_NODE)
    add_test(NAME winand_devtools.jadx_backend COMMAND "${WINAND_DEVTOOLS_NODE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/jadx_backend_tests.js")
endif()

add_executable(winand_devtools_lldb_router_tests tests/lldb_router_tests.cpp protocol/dap_framing.cpp)
winand_apply_defaults(winand_devtools_lldb_router_tests)
target_include_directories(winand_devtools_lldb_router_tests PRIVATE backends protocol)
add_test(NAME winand_devtools.lldb_router COMMAND winand_devtools_lldb_router_tests)

add_executable(winand_devtools_lldb_worker_fixture tests/lldb_worker_fixture.cpp protocol/dap_framing.cpp protocol/dap_transport.cpp)
winand_apply_defaults(winand_devtools_lldb_worker_fixture)
target_include_directories(winand_devtools_lldb_worker_fixture PRIVATE protocol)
target_link_libraries(winand_devtools_lldb_worker_fixture PRIVATE winand_common ws2_32)
add_dependencies(winand_devtools_dap_tests winand_devtools_lldb_worker_fixture)
winand_dap_test(lldb_broker_stdio winand_devtools_lldb_worker_fixture --lldb-broker)
winand_dap_test(lldb_broker_tcp winand_devtools_lldb_worker_fixture --lldb-broker --tcp)
winand_dap_test(lldb_broker_no_initialized_event winand_devtools_lldb_worker_fixture --lldb-broker-no-initialized)
# Required real LLDB test: staging is part of the adapter target, so this
# regression must run rather than disappear when no system LLVM is installed.
winand_dap_test(lldb_native winand_devtools_native_step_fixture --lldb-native --source "${step_source}"
    --worker "${winand_private_llvm}/bin/lldb-dap.exe")
set_tests_properties(winand_devtools.lldb_native PROPERTIES TIMEOUT 90)

add_executable(winand_devtools_session_ids_tests tests/session_ids_tests.cpp)
winand_apply_defaults(winand_devtools_session_ids_tests)
target_include_directories(winand_devtools_session_ids_tests PRIVATE backends)
target_link_libraries(winand_devtools_session_ids_tests PRIVATE winand_common)
add_test(NAME winand_devtools.session_ids COMMAND winand_devtools_session_ids_tests)
add_test(NAME winand_devtools.dependency_stage COMMAND "${CMAKE_COMMAND}"
    "-DSTAGE_SCRIPT=${winand_stage_script}" "-DTEST_DIR=${CMAKE_CURRENT_BINARY_DIR}/stage-test"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/dependency_stage_tests.cmake")

add_executable(winand_devtools_jadx_index_tests tests/jadx_source_index_tests.cpp backends/jadx_source_index.cpp)
winand_apply_defaults(winand_devtools_jadx_index_tests)
target_include_directories(winand_devtools_jadx_index_tests PRIVATE backends)
target_link_libraries(winand_devtools_jadx_index_tests PRIVATE winand_common)
add_test(NAME winand_devtools.jadx_source_index COMMAND winand_devtools_jadx_index_tests)

add_executable(winand_devtools_source_policy_tests tests/source_policy_tests.cpp)
winand_apply_defaults(winand_devtools_source_policy_tests)
target_include_directories(winand_devtools_source_policy_tests PRIVATE backends)
add_test(NAME winand_devtools.source_policy COMMAND winand_devtools_source_policy_tests
    "${CMAKE_CURRENT_BINARY_DIR}/source-policy-fixture")

add_executable(winand_devtools_mixed_transport_tests tests/mixed_transport_tests.cpp)
winand_apply_defaults(winand_devtools_mixed_transport_tests)
target_include_directories(winand_devtools_mixed_transport_tests PRIVATE backends protocol)
add_test(NAME winand_devtools.mixed_transport COMMAND winand_devtools_mixed_transport_tests)
