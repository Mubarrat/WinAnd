cmake_minimum_required(VERSION 3.24)

# Overlay the verified official embeddable CPython distribution onto LLVM's
# private bin directory. No installation, registry writes or PATH changes.
foreach(required IN ITEMS PYTHON_ROOT LLVM_ROOT)
    if(NOT DEFINED ${required} OR "${${required}}" STREQUAL "")
        message(FATAL_ERROR "Missing LLDB runtime staging argument: ${required}")
    endif()
endforeach()
foreach(required IN ITEMS python310.dll python3.dll python310.zip python310._pth LICENSE.txt)
    if(NOT EXISTS "${PYTHON_ROOT}/${required}")
        message(FATAL_ERROR "Incomplete CPython 3.10 archive: ${required}")
    endif()
endforeach()
if(NOT EXISTS "${LLVM_ROOT}/bin/lldb-dap.exe")
    message(FATAL_ERROR "Stage the private LLVM distribution before CPython")
endif()
set(bin "${LLVM_ROOT}/bin")
file(SHA256 "${CMAKE_SCRIPT_MODE_FILE}" overlay_script_hash)
set(overlay_key "")
if(EXISTS "${PYTHON_ROOT}/.winand-dependency" AND EXISTS "${LLVM_ROOT}/.winand-dependency")
    file(READ "${PYTHON_ROOT}/.winand-dependency" python_identity)
    file(READ "${LLVM_ROOT}/.winand-dependency" llvm_identity)
    string(SHA256 overlay_key "${overlay_script_hash}\n${python_identity}\n${llvm_identity}")
endif()
set(overlay_stamp "${LLVM_ROOT}/.winand-verified-python")
if(CHECK_RUNTIME AND overlay_key AND EXISTS "${overlay_stamp}" AND EXISTS "${bin}/python310.dll"
   AND EXISTS "${bin}/python310._pth" AND EXISTS "${bin}/python310.zip")
    file(READ "${overlay_stamp}" verified_key)
    if(verified_key STREQUAL overlay_key)
        return()
    endif()
endif()
file(GLOB runtime_files LIST_DIRECTORIES false
    "${PYTHON_ROOT}/*.dll" "${PYTHON_ROOT}/*.pyd"
    "${PYTHON_ROOT}/python.exe" "${PYTHON_ROOT}/pythonw.exe"
    "${PYTHON_ROOT}/python310.zip")
foreach(source IN LISTS runtime_files)
    get_filename_component(name "${source}" NAME)
    string(TOLOWER "${name}" lower_name)
    # Do not downgrade Microsoft's shared VC runtime files if LLVM already
    # carries its own. The embeddable archive supplies them when absent.
    if(lower_name MATCHES "^vcruntime[0-9_]*\\.dll$" AND EXISTS "${bin}/${name}")
        continue()
    endif()
    file(COPY_FILE "${source}" "${bin}/${name}" ONLY_IF_DIFFERENT)
endforeach()

# CPython's DLL-specific _pth file makes imports independent of PYTHONHOME,
# PYTHONPATH, registry entries and any system Python installation. On Windows
# LLVM's Python bindings reside in lib/site-packages. Keep the private package
# path explicit; do not enable automatic site/user-site initialization.
set(pth "python310.zip\n.\n../lib/site-packages\n../lib/python3.10/site-packages\n")
set(current "")
if(EXISTS "${bin}/python310._pth")
    file(READ "${bin}/python310._pth" current)
endif()
if(NOT current STREQUAL pth)
    file(WRITE "${bin}/python310._pth" "${pth}")
endif()
file(MAKE_DIRECTORY "${LLVM_ROOT}/licenses")
file(COPY_FILE "${PYTHON_ROOT}/LICENSE.txt" "${LLVM_ROOT}/licenses/CPython-LICENSE.txt" ONLY_IF_DIFFERENT)
message(STATUS "Private LLDB CPython 3.10 runtime staged")

# Fail the build with the actual loader/interpreter diagnostic, instead of
# installing a distribution that cannot start. Disable user LLDB init files.
if(CHECK_RUNTIME)
    if(NOT EXISTS "${bin}/lldb.exe")
        message(FATAL_ERROR "Private LLVM distribution lacks lldb.exe")
    endif()
    # LLDB on Windows can lose Python stdout even when the script executes.
    # Use a fresh file as proof of execution, never the echoed command or
    # the debugger's exit code alone. The filename is relative to bin so
    # Windows path escaping cannot interfere with the Python command.
    string(RANDOM LENGTH 24 ALPHABET 0123456789abcdef probe_id)
    set(probe_name ".winand-python-${probe_id}.ready")
    set(probe "${bin}/${probe_name}")
    file(REMOVE "${probe}")
    execute_process(COMMAND "${bin}/lldb.exe" --batch --no-lldbinit
        -o "script import sys, encodings, lldb, pathlib; assert sys.version_info[:2] == (3, 10); assert hasattr(lldb, 'SBDebugger'); pathlib.Path('${probe_name}').write_text('${probe_id}', encoding='ascii')"
        WORKING_DIRECTORY "${bin}" TIMEOUT 30 RESULT_VARIABLE result
        OUTPUT_VARIABLE output ERROR_VARIABLE errors)
    set(proof "")
    if(EXISTS "${probe}")
        file(READ "${probe}" proof LIMIT 128)
        file(REMOVE "${probe}")
    endif()
    if(NOT result STREQUAL "0" OR NOT proof STREQUAL probe_id)
        message(FATAL_ERROR "Private LLDB Python execution could not be verified (${result}):\n${output}\n${errors}")
    endif()
    message(STATUS "Private LLDB Python startup verified")
    if(overlay_key)
        file(WRITE "${overlay_stamp}" "${overlay_key}")
    endif()
endif()
