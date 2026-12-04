if(NOT DEFINED BUILD_DIR OR NOT DEFINED TEST_ROOT)
    message(FATAL_ERROR "BUILD_DIR and TEST_ROOT are required")
endif()

string(RANDOM LENGTH 16 ALPHABET 0123456789abcdef install_id)
set(prefix "${TEST_ROOT}/${install_id}")
execute_process(COMMAND "${CMAKE_COMMAND}" --install "${BUILD_DIR}" --config Release --prefix "${prefix}"
    RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
if(NOT result STREQUAL "0")
    message(FATAL_ERROR "Release runtime install failed (${result}):\n${output}\n${error}")
endif()

set(runtime_bin "${prefix}/winandsys/bin")
foreach(required IN ITEMS winand_runtime.dll winand_framework.dll winand_art_bridge.dll libbionic-win.dll
        vcruntime140.dll vcruntime140_1.dll msvcp140.dll)
    if(NOT EXISTS "${runtime_bin}/${required}")
        message(FATAL_ERROR "Release runtime install is missing ${required}")
    endif()
endforeach()
file(GLOB_RECURSE debug_dlls "${runtime_bin}/*d.dll")
if(debug_dlls)
    message(FATAL_ERROR "Release runtime install contains Debug DLLs: ${debug_dlls}")
endif()
