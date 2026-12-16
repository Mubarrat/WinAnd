set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/bin")
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/bin")
set(WINAND_PATCHED_ART_DIR "" CACHE PATH
    "Deprecated and unsupported. Use WINAND_WUGE_ART_DIR or WINAND_UNPATCHED_ART_DIR")
set(WINAND_UNPATCHED_ART_DIR "" CACHE PATH
    "Optional pinned unpatched ART artifacts with explicit unpatched-source provenance")
set(WINAND_WUGE_ART_DIR "" CACHE PATH
    "Optional pinned ART artifacts with the WUGE runtime publication adapter")
option(WINAND_FETCH_AOSP_PREBUILTS "Download or stage AOSP libraries and binary plans during the build" ON)

# ANGLE is opt-in until the Android native-window/HWUI path is complete.
# Package bits come from the pinned manifest under angle/; ordinary CMake
# configure never downloads or resolves this dependency.
set(WINAND_ANGLE_PACKAGE_ROOT "" CACHE PATH
    "Optional x64 vcpkg ANGLE installed root for runtime staging and EGL tests")
if(WINAND_ANGLE_PACKAGE_ROOT)
    foreach(angle_file IN ITEMS
            "${WINAND_ANGLE_PACKAGE_ROOT}/bin/libEGL.dll"
            "${WINAND_ANGLE_PACKAGE_ROOT}/bin/libGLESv2.dll"
            "${WINAND_ANGLE_PACKAGE_ROOT}/bin/libz.dll"
            "${WINAND_ANGLE_PACKAGE_ROOT}/debug/bin/libEGL.dll"
            "${WINAND_ANGLE_PACKAGE_ROOT}/debug/bin/libGLESv2.dll"
            "${WINAND_ANGLE_PACKAGE_ROOT}/debug/bin/libzd.dll"
            "${WINAND_ANGLE_PACKAGE_ROOT}/share/angle/copyright")
        if(NOT EXISTS "${angle_file}")
            message(FATAL_ERROR "WINAND_ANGLE_PACKAGE_ROOT is missing ${angle_file}")
        endif()
    endforeach()
endif()

if(MSVC)
    # Keep every WinAndSys DLL on the same dynamic Release CRT. Debug uses its
    # normal debug CRT locally and is never included by the Release install.
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")
endif()

add_subdirectory(winandsys)
add_subdirectory(libbionic-win)
add_subdirectory(winand_framework)
add_subdirectory(winand_runtime)

if(MSVC)
    # Ask the toolchain module for its matching app-local Release CRT. Select
    # only the three DLLs used by WinAndSys and make the Release install fail
    # at configure time if the toolchain cannot provide all of them.
    set(CMAKE_INSTALL_DEBUG_LIBRARIES FALSE)
    set(CMAKE_INSTALL_DEBUG_LIBRARIES_ONLY FALSE)
    set(CMAKE_INSTALL_UCRT_LIBRARIES FALSE)
    set(CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS_SKIP TRUE)
    include(InstallRequiredSystemLibraries)

    set(winand_required_release_crt_names
        msvcp140.dll
        vcruntime140.dll
        vcruntime140_1.dll)
    set(winand_release_crt_files "")
    foreach(runtime_library IN LISTS CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS)
        get_filename_component(runtime_name "${runtime_library}" NAME)
        if(runtime_name IN_LIST winand_required_release_crt_names)
            list(APPEND winand_release_crt_files "${runtime_library}")
        endif()
    endforeach()
    foreach(required_runtime IN LISTS winand_required_release_crt_names)
        set(found_runtime FALSE)
        foreach(runtime_library IN LISTS winand_release_crt_files)
            get_filename_component(runtime_name "${runtime_library}" NAME)
            if("${runtime_name}" STREQUAL "${required_runtime}")
                set(found_runtime TRUE)
                break()
            endif()
        endforeach()
        if(NOT found_runtime)
            message(FATAL_ERROR "The active MSVC toolchain did not provide ${required_runtime}")
        endif()
    endforeach()

    install(TARGETS winand_runtime winand_framework winand_art_bridge libbionic-win winandsys winand_aot_worker winand_native_prep
        RUNTIME DESTINATION winandsys/bin
        LIBRARY DESTINATION winandsys/bin
        CONFIGURATIONS Release)
    install(FILES ${winand_release_crt_files}
        DESTINATION winandsys/bin
        CONFIGURATIONS Release)
    if(WINAND_ANGLE_PACKAGE_ROOT)
        install(FILES
            "${WINAND_ANGLE_PACKAGE_ROOT}/bin/libEGL.dll"
            "${WINAND_ANGLE_PACKAGE_ROOT}/bin/libGLESv2.dll"
            "${WINAND_ANGLE_PACKAGE_ROOT}/bin/libz.dll"
            "${WINAND_ANGLE_PACKAGE_ROOT}/share/angle/copyright"
            DESTINATION winandsys/bin/angle
            CONFIGURATIONS Release)
    endif()

    if(CMAKE_BUILD_TYPE STREQUAL "Release")
        add_test(NAME winandsys.release_crt_install
            COMMAND "${CMAKE_COMMAND}"
                "-DBUILD_DIR=${PROJECT_BINARY_DIR}"
                "-DTEST_ROOT=${CMAKE_CURRENT_BINARY_DIR}/release-crt-install-test"
                -P "${CMAKE_CURRENT_LIST_DIR}/tests/release_crt_install.cmake")
    endif()
endif()

set(WINAND_AOSP_SYSTEM_IMAGE "" CACHE FILEPATH "Optional local x86-64 system.img; empty downloads current AOSP CI image")
if(WINAND_PATCHED_ART_DIR)
    message(FATAL_ERROR "WINAND_PATCHED_ART_DIR is deprecated and unsupported; use WINAND_WUGE_ART_DIR")
endif()
if(WINAND_UNPATCHED_ART_DIR AND WINAND_WUGE_ART_DIR)
    message(FATAL_ERROR "Select either WINAND_UNPATCHED_ART_DIR or WINAND_WUGE_ART_DIR")
endif()
if((WINAND_UNPATCHED_ART_DIR OR WINAND_WUGE_ART_DIR) AND NOT WINAND_FETCH_AOSP_PREBUILTS)
    message(FATAL_ERROR "ART artifact overrides require WINAND_FETCH_AOSP_PREBUILTS=ON")
endif()
if(WINAND_FETCH_AOSP_PREBUILTS)
    include(cmake/FetchAospPrebuilts.cmake)
    add_dependencies(winand_runtime aosp_prebuilts)
endif()
add_test(NAME winandsys.native_plan_cache
    COMMAND "${CMAKE_COMMAND}"
        "-DTEST_ROOT=${CMAKE_CURRENT_BINARY_DIR}/native-plan-cache-test"
        -P "${CMAKE_CURRENT_LIST_DIR}/tests/native_plan_cache_test.cmake")
add_test(NAME winandsys.unpatched_art_validation
    COMMAND "${CMAKE_COMMAND}"
        "-DTEST_ROOT=${CMAKE_CURRENT_BINARY_DIR}/unpatched-art-validation-test"
        -P "${CMAKE_CURRENT_LIST_DIR}/tests/unpatched_art_validation_test.cmake")
add_test(NAME winandsys.wuge_art_validation
    COMMAND "${CMAKE_COMMAND}"
        "-DTEST_ROOT=${CMAKE_CURRENT_BINARY_DIR}/wuge-art-validation-test"
        "-DWUGE_PATCH_FILE=${CMAKE_CURRENT_LIST_DIR}/../art-wuge-runtime.patch"
        -P "${CMAKE_CURRENT_LIST_DIR}/tests/wuge_art_validation_test.cmake")
