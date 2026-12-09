add_library(winand_framework SHARED
    src/framework_session.cpp
    src/native_host.cpp
    src/startup_window.cpp
    src/window.cpp
    src/menu.cpp)
winand_apply_defaults(winand_framework)
target_compile_features(winand_framework PRIVATE cxx_std_23)
target_compile_definitions(winand_framework PRIVATE WINAND_FRAMEWORK_BUILD)
target_include_directories(winand_framework PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(winand_framework PUBLIC winand_common PRIVATE d3d11 dxgi dcomp ole32 user32 shell32 comctl32 gdi32)

add_executable(winand_framework_tests tests/framework_tests.cpp)
winand_apply_defaults(winand_framework_tests)
target_link_libraries(winand_framework_tests PRIVATE winand_framework)
add_test(NAME winand_framework.missing_engine
    COMMAND winand_framework_tests "${CMAKE_CURRENT_BINARY_DIR}/missing-engine")
