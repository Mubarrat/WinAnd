file(GLOB_RECURSE WINAND_CLI_SOURCES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/src/*.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/*.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/*.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/*.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/*.h"
)

set(WINAND_STUB_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../winand_stub")
winand_add_common(winand_common_static)
winand_apply_defaults(winand_common_static)
if(MSVC)
    set_property(TARGET winand_common_static PROPERTY MSVC_RUNTIME_LIBRARY
        "$<IF:$<CONFIG:Release>,MultiThreaded,$<IF:$<CONFIG:Debug>,MultiThreadedDebugDLL,MultiThreadedDLL>>")
endif()

add_executable(winand
    ${WINAND_CLI_SOURCES}
    "${WINAND_STUB_SOURCE_DIR}/src/stub/app_info.cpp"
    "${WINAND_STUB_SOURCE_DIR}/src/stub/args.cpp"
    "${WINAND_STUB_SOURCE_DIR}/src/stub/locator.cpp"
    "${WINAND_STUB_SOURCE_DIR}/src/stub/runtime_host.cpp"
)
winand_apply_defaults(winand)
if(MSVC)
    set_property(TARGET winand PROPERTY MSVC_RUNTIME_LIBRARY
        "$<IF:$<CONFIG:Release>,MultiThreaded,$<IF:$<CONFIG:Debug>,MultiThreadedDebugDLL,MultiThreadedDLL>>")
    set(WINAND_CLI_TRANSLATION_TARGET winand_guest_instruction_translation_cli)
else()
    set(WINAND_CLI_TRANSLATION_TARGET winand_guest_instruction_translation)
endif()

target_include_directories(winand PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
    "${WINAND_STUB_SOURCE_DIR}/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
)

target_link_libraries(winand PRIVATE
    winand_common_static
    ${WINAND_CLI_TRANSLATION_TARGET}
    advapi32
    bcrypt
    shell32
    winhttp
    windowscodecs
    d3d11
    d2d1
    ole32
    version
    shlwapi
    xmllite
)

add_executable(winand_cli_tests tests/cli_tests.cpp)
winand_apply_defaults(winand_cli_tests)
target_include_directories(winand_cli_tests PRIVATE "../tests/include")
target_link_libraries(winand_cli_tests PRIVATE winand_common version)
add_dependencies(winand_cli_tests winand winand_stub_test_runtime)
add_test(NAME winand.cli COMMAND winand_cli_tests
    "$<TARGET_FILE:winand>" "$<TARGET_FILE_DIR:winand_stub_test_runtime>" "${CMAKE_CURRENT_BINARY_DIR}/test-cli")
set_tests_properties(winand.cli PROPERTIES TIMEOUT 90)
add_test(NAME winand.app_launch_metadata COMMAND winand_cli_tests
    "$<TARGET_FILE:winand>" "$<TARGET_FILE_DIR:winand_stub_test_runtime>"
    "${CMAKE_CURRENT_BINARY_DIR}/test-app-metadata" --app-metadata)
set_tests_properties(winand.app_launch_metadata PROPERTIES TIMEOUT 30)
add_test(NAME winand.app_icon COMMAND winand_cli_tests
    "$<TARGET_FILE:winand>" "$<TARGET_FILE_DIR:winand_stub_test_runtime>"
    "${CMAKE_CURRENT_BINARY_DIR}/test-app-icon" --adaptive-icon)
set_tests_properties(winand.app_icon PROPERTIES TIMEOUT 30)

add_executable(winand_typed_cli_tests tests/cli.cpp)
winand_apply_defaults(winand_typed_cli_tests)
target_include_directories(winand_typed_cli_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(winand_typed_cli_tests PRIVATE winand_common)
add_test(NAME winand.typed_cli COMMAND winand_typed_cli_tests)

add_executable(winand_native_preparation_tests
    tests/native_preparation_tests.cpp
    src/elf_function_ranges.cpp)
winand_apply_defaults(winand_native_preparation_tests)
target_include_directories(winand_native_preparation_tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src")
add_test(NAME winand.native_preparation COMMAND winand_native_preparation_tests)

if(WIN32)
    add_executable(winand_service_test_worker tests/service_worker.cpp)
    winand_apply_defaults(winand_service_test_worker)
    add_executable(winand_service_tests tests/service_tests.cpp)
    winand_apply_defaults(winand_service_tests)
    target_include_directories(winand_service_tests PRIVATE "../tests/include")
    add_dependencies(winand_service_tests winand winand_service_test_worker winandsys)
    add_test(NAME winand.service_lifecycle COMMAND winand_service_tests
        "$<TARGET_FILE:winand>" "$<TARGET_FILE:winand_service_test_worker>" "$<TARGET_FILE:winandsys>"
        "${CMAKE_CURRENT_BINARY_DIR}/test-service")
    set_tests_properties(winand.service_lifecycle PROPERTIES TIMEOUT 210)
endif()
