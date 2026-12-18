# A packaged application host always uses the release CRT and release compiler
# flags, even when the runtime and the developer tools are built in Debug.
# Keep this in a separate directory: changing the global flags would also
# change the runtime, CLI and test fixtures.
if(MSVC)
    foreach(config IN ITEMS DEBUG RELWITHDEBINFO MINSIZEREL)
        foreach(kind IN ITEMS C_FLAGS CXX_FLAGS EXE_LINKER_FLAGS STATIC_LINKER_FLAGS)
            set(CMAKE_${kind}_${config} "${CMAKE_${kind}_RELEASE}")
        endforeach()
    endforeach()
    set(CMAKE_MSVC_RUNTIME_LIBRARY MultiThreaded)
endif()

function(winand_apply_host_defaults target_name)
    target_compile_definitions(${target_name} PRIVATE
        UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX NDEBUG)
    if(MSVC)
        target_compile_definitions(${target_name} PRIVATE _ITERATOR_DEBUG_LEVEL=0)
        target_compile_options(${target_name} PRIVATE /W4 /utf-8 /Gw /Gy /U_DEBUG)
        if(WINAND_BUILD_DEVTOOLS)
            # CodeView in intermediate objects; no compiler PDB beside the host.
            target_compile_options(${target_name} PRIVATE /Z7)
        endif()
    endif()
endfunction()

# Do not link the Debug winand_common library into a release-CRT executable.
# Both libraries use the same source list, but have independent compiler flags.
winand_add_common(winand_common_stub)
winand_apply_host_defaults(winand_common_stub)

set(stub_source_dir "${CMAKE_CURRENT_SOURCE_DIR}/..")
add_executable(winand_stub WIN32
    ${WINAND_STUB_SOURCES}
    ${WINAND_STUB_HEADERS}
    "${stub_source_dir}/winand_stub.manifest"
)
winand_apply_host_defaults(winand_stub)
target_include_directories(winand_stub PRIVATE
    "${stub_source_dir}/include"
    "${stub_source_dir}/src")
target_link_libraries(winand_stub PRIVATE
    winand_common_stub user32 shell32 advapi32 comctl32 version ole32)

if(MSVC)
    # Same code-folding policy in every configuration. Avoid giving distinct
    # source functions the same address when private symbols are available.
    target_link_options(winand_stub PRIVATE /INCREMENTAL:NO /OPT:REF /OPT:NOICF)
    if(WINAND_BUILD_DEVTOOLS)
        # Keep the PDB exclusively in the DevTools symbol store. The tiny
        # CodeView identity in the host remains necessary for LLDB to find and
        # verify that PDB. No PDB is copied into a packaged application.
        set_target_properties(winand_stub PROPERTIES
            PDB_NAME winand_stub
            PDB_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/devtools/symbols/$<CONFIG>")
        target_link_options(winand_stub PRIVATE /DEBUG:FULL)
    else()
        target_link_options(winand_stub PRIVATE /DEBUG:NONE)
    endif()
endif()

if(MSVC AND WINAND_BUILD_DEVTOOLS)
    add_test(NAME winand_stub.private_symbols COMMAND "${CMAKE_COMMAND}"
        "-DSTUB=$<TARGET_FILE:winand_stub>"
        "-DPDB=$<TARGET_PDB_FILE:winand_stub>"
        "-DCLI=$<TARGET_FILE:winand>"
        "-DCONFIG=$<CONFIG>"
        "-DLLVM=$<TARGET_FILE_DIR:winand_devtools_adapter>/llvm/bin"
        "-DWORK=${CMAKE_CURRENT_BINARY_DIR}/test-symbols/$<CONFIG>"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/../tests/private_symbols.cmake")
    set_tests_properties(winand_stub.private_symbols PROPERTIES TIMEOUT 60)
endif()
