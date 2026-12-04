# WinAnd's private native debugger distribution. These hashes are from the
# official release asset metadata, not a mutable download alias.
set(WINAND_DEVTOOLS_DOWNLOAD_CACHE "${CMAKE_BINARY_DIR}/_deps/downloads" CACHE PATH
    "Cache for verified WinAnd DevTools release archives")
option(WINAND_DEVTOOLS_OFFLINE "Use only previously verified DevTools downloads" OFF)
option(WINAND_DEVTOOLS_STAGE_JADX "Stage the headless JADX distribution" ON)
set(winand_stage_script "${CMAKE_CURRENT_LIST_DIR}/StageDebugDependency.cmake")
set(winand_private_llvm "${CMAKE_CURRENT_BINARY_DIR}/bin/llvm")
set(winand_private_jadx "${CMAKE_CURRENT_BINARY_DIR}/bin/jadx")
# Official LLVM 21.1 Windows x64 binaries link against CPython 3.10.
# Keep the original Python archive/extraction separate from the LLVM tree,
# then place the runtime files beside liblldb.dll for Windows DLL resolution.
set(winand_private_python "${CMAKE_CURRENT_BINARY_DIR}/_deps/python310")
set(winand_python_version "3.10.11")
set(winand_llvm_version "21.1.8")
set(winand_llvm_asset "clang+llvm-${winand_llvm_version}-x86_64-pc-windows-msvc.tar.xz")
set(winand_llvm_release "https://github.com/llvm/llvm-project/releases/download/llvmorg-${winand_llvm_version}")
set(winand_llvm_source "https://raw.githubusercontent.com/llvm/llvm-project/llvmorg-${winand_llvm_version}")
if(NOT WIN32 OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8 OR NOT CMAKE_SYSTEM_PROCESSOR MATCHES "^(AMD64|amd64|x86_64|X86_64)$")
    message(FATAL_ERROR "The pinned WinAnd LLDB distribution targets Windows x64")
endif()
set(lldb_stamp "${CMAKE_CURRENT_BINARY_DIR}/lldb-stage.stamp")
add_custom_command(OUTPUT "${lldb_stamp}"
    COMMAND "${CMAKE_COMMAND}"
        "-DCACHE_DIR=${WINAND_DEVTOOLS_DOWNLOAD_CACHE}"
        "-DDESTINATION=${winand_private_llvm}"
        "-DARCHIVE_NAME=${winand_llvm_asset}"
        "-DURL=${winand_llvm_release}/clang%2Bllvm-${winand_llvm_version}-x86_64-pc-windows-msvc.tar.xz"
        "-DSHA256=749d22f565fcd5718dbed06512572d0e5353b502c03fe1f7f17ee8b8aca21a47"
        "-DREQUIRED_FILE=bin/lldb-dap.exe"
        "-DLLVM_LICENSE_URL=${winand_llvm_source}/llvm/LICENSE.TXT"
        "-DLLVM_LICENSE_HASH=8d85c1057d742e597985c7d4e6320b015a9139385cff4cbae06ffc0ebe89afee"
        "-DLLDB_LICENSE_URL=${winand_llvm_source}/lldb/LICENSE.TXT"
        "-DLLDB_LICENSE_HASH=76be4deddeef87f6fa9940f4992a9506c7bb222af60eb3b2a47cf65719528bbe"
        "-DCLANG_LICENSE_URL=${winand_llvm_source}/clang/LICENSE.TXT"
        "-DCLANG_LICENSE_HASH=ebcd9bbf783a73d05c53ba4d586b8d5813dcdf3bbec50265860ccc885e606f47"
        "-DOFFLINE=${WINAND_DEVTOOLS_OFFLINE}"
        -P "${winand_stage_script}"
    COMMAND "${CMAKE_COMMAND}"
        "-DCACHE_DIR=${WINAND_DEVTOOLS_DOWNLOAD_CACHE}"
        "-DDESTINATION=${winand_private_python}"
        "-DARCHIVE_NAME=python-${winand_python_version}-embed-amd64.zip"
        "-DURL=https://www.python.org/ftp/python/${winand_python_version}/python-${winand_python_version}-embed-amd64.zip"
        "-DSHA256=608619f8619075629c9c69f361352a0da6ed7e62f83a0e19c63e0ea32eb7629d"
        "-DREQUIRED_FILE=python310.dll"
        "-DREQUIRED_FILES=python3.dll;python310.zip;python310._pth"
        "-DREQUIRE_LICENSE=LICENSE.txt"
        "-DOFFLINE=${WINAND_DEVTOOLS_OFFLINE}"
        -P "${winand_stage_script}"
    COMMAND "${CMAKE_COMMAND}"
        "-DPYTHON_ROOT=${winand_private_python}"
        "-DLLVM_ROOT=${winand_private_llvm}"
        -DCHECK_RUNTIME=ON
        -P "${CMAKE_CURRENT_LIST_DIR}/StageLldbPython.cmake"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${CMAKE_CURRENT_SOURCE_DIR}/THIRD_PARTY_NOTICES.md"
        "${CMAKE_CURRENT_BINARY_DIR}/bin/THIRD_PARTY_NOTICES.md"
    COMMAND "${CMAKE_COMMAND}" -E touch "${lldb_stamp}"
    DEPENDS "${winand_stage_script}" "${CMAKE_CURRENT_LIST_FILE}"
        "${CMAKE_CURRENT_LIST_DIR}/StageLldbPython.cmake"
        "${CMAKE_CURRENT_SOURCE_DIR}/THIRD_PARTY_NOTICES.md"
    USES_TERMINAL VERBATIM)
add_custom_target(winand_devtools_lldb_stage DEPENDS "${lldb_stamp}")
add_dependencies(winand_devtools_adapter winand_devtools_lldb_stage)

if(WINAND_DEVTOOLS_STAGE_JADX)
    set(jadx_stamp "${CMAKE_CURRENT_BINARY_DIR}/jadx-stage.stamp")
    add_custom_command(OUTPUT "${jadx_stamp}"
        COMMAND "${CMAKE_COMMAND}"
            "-DCACHE_DIR=${WINAND_DEVTOOLS_DOWNLOAD_CACHE}"
            "-DDESTINATION=${winand_private_jadx}"
            "-DARCHIVE_NAME=jadx-1.5.3.zip"
            "-DURL=https://github.com/skylot/jadx/releases/download/v1.5.3/jadx-1.5.3.zip"
            "-DSHA256=8280f3799c0273fe797a2bcd90258c943e451fd195f13d05400de5e6451d15ec"
            "-DREQUIRED_FILE=bin/jadx.bat"
            "-DREQUIRE_LICENSE=LICENSE"
            "-DJADX_NOTICE_URL=https://raw.githubusercontent.com/skylot/jadx/v1.5.3/NOTICE"
            "-DJADX_NOTICE_HASH=3f34304fa0b9da79fae989cca556d22bd3d08786d6ba171f529a00bfc880e365"
            "-DOFFLINE=${WINAND_DEVTOOLS_OFFLINE}"
            -P "${winand_stage_script}"
        COMMAND "${CMAKE_COMMAND}" -E touch "${jadx_stamp}"
        DEPENDS "${winand_stage_script}" "${CMAKE_CURRENT_LIST_FILE}"
        USES_TERMINAL VERBATIM)
    add_custom_target(winand_devtools_jadx_stage DEPENDS "${jadx_stamp}")
    add_dependencies(winand_devtools_adapter winand_devtools_jadx_stage)
endif()
