option(WINAND_BUILD_DEVTOOLS_GUI "Build the optional Developer Tools GUI" OFF)
if(WINAND_BUILD_DEVTOOLS_GUI)
add_executable(winand_devtools WIN32
    src/main.cpp src/main_window.cpp src/workbench_view_model.cpp src/live_capture.cpp src/view/WorkbenchView.cpp src/launch_log.cpp)
winand_apply_defaults(winand_devtools)
target_compile_features(winand_devtools PRIVATE cxx_std_23)
set_target_properties(winand_devtools PROPERTIES
    OUTPUT_NAME "winand_devtools"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/bin"
)
target_include_directories(winand_devtools PRIVATE include)
target_link_libraries(winand_devtools PRIVATE winand_common user32 comdlg32 shell32)

include(cmake/WinUI.cmake)

endif()

