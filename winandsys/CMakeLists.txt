set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/bin")
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/bin")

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

    install(TARGETS winand_runtime winand_framework winand_art_bridge libbionic-win winandsys
        RUNTIME DESTINATION winandsys/bin
        LIBRARY DESTINATION winandsys/bin
        CONFIGURATIONS Release)
    install(FILES ${winand_release_crt_files}
        DESTINATION winandsys/bin
        CONFIGURATIONS Release)

    if(CMAKE_BUILD_TYPE STREQUAL "Release")
        add_test(NAME winandsys.release_crt_install
            COMMAND "${CMAKE_COMMAND}"
                "-DBUILD_DIR=${PROJECT_BINARY_DIR}"
                "-DTEST_ROOT=${CMAKE_CURRENT_BINARY_DIR}/release-crt-install-test"
                -P "${CMAKE_CURRENT_LIST_DIR}/tests/release_crt_install.cmake")
    endif()
endif()

set(WINAND_AOSP_SYSTEM_IMAGE "" CACHE FILEPATH "Optional local x86-64 system.img; empty downloads current AOSP CI image")
option(WINAND_FETCH_AOSP_PREBUILTS "Download or stage AOSP libraries and binary plans during the build" ON)
if(WINAND_FETCH_AOSP_PREBUILTS)
    include(cmake/FetchAospPrebuilts.cmake)
    add_dependencies(winand_runtime aosp_prebuilts)
endif()
