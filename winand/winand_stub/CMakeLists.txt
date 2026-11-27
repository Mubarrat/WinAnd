file(GLOB_RECURSE WINAND_STUB_SOURCES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/src/*.cpp"
)

file(GLOB_RECURSE WINAND_STUB_HEADERS CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/include/*.h"
)

add_executable(winand_stub WIN32
    ${WINAND_STUB_SOURCES}
    ${WINAND_STUB_HEADERS}
    "${CMAKE_CURRENT_SOURCE_DIR}/winand_stub.manifest"
)

winand_apply_defaults(winand_stub)

target_include_directories(winand_stub
    PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
)

target_link_libraries(winand_stub
    PRIVATE
        winand_common
        user32
        shell32
        advapi32
        comctl32
        version
        ole32
)

add_library(winand_stub_test_runtime SHARED tests/runtime_fixture.cpp)
winand_apply_defaults(winand_stub_test_runtime)
target_link_libraries(winand_stub_test_runtime PRIVATE winand_common)
set_target_properties(winand_stub_test_runtime PROPERTIES
    OUTPUT_NAME winand_runtime
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/test-runtime"
    ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/test-runtime")
add_executable(winand_stub_tests tests/stub_tests.cpp)
winand_apply_defaults(winand_stub_tests)
target_include_directories(winand_stub_tests PRIVATE "../tests/include")
add_dependencies(winand_stub_tests winand winand_stub_test_runtime)
add_test(NAME winand_stub.packaged_launch COMMAND winand_stub_tests
    "$<TARGET_FILE:winand>" "$<TARGET_FILE_DIR:winand_stub_test_runtime>" "${CMAKE_CURRENT_BINARY_DIR}/test-launch")
set_tests_properties(winand_stub.packaged_launch PROPERTIES TIMEOUT 35)
