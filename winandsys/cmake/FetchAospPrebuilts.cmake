include(FetchContent)

set(WINAND_AOSP_SYSTEM_IMAGE "" CACHE FILEPATH "x86-64 system.img from AOSP CI or a local AOSP build")
set(WINAND_AOSP_IMAGE_NOTICES "" CACHE FILEPATH "Optional notices from the AOSP image build")
if(NOT WINAND_AOSP_SYSTEM_IMAGE OR NOT EXISTS "${WINAND_AOSP_SYSTEM_IMAGE}" OR
   IS_DIRECTORY "${WINAND_AOSP_SYSTEM_IMAGE}")
    message(FATAL_ERROR "Set WINAND_AOSP_SYSTEM_IMAGE to an x86-64 system.img from AOSP CI or a local AOSP build")
endif()
if(WINAND_AOSP_IMAGE_NOTICES AND (NOT EXISTS "${WINAND_AOSP_IMAGE_NOTICES}" OR
   IS_DIRECTORY "${WINAND_AOSP_IMAGE_NOTICES}"))
    message(FATAL_ERROR "WINAND_AOSP_IMAGE_NOTICES must refer to a notices file")
endif()
option(WINAND_AOSP_PREPARE_NATIVE "Prepare and verify native AOT artifacts while staging AOSP" ON)
set(WINAND_FIPS_LAYOUT_DIR "" CACHE PATH "Matching BoringCrypto layouts named by original ELF SHA-256")
set(aosp_native_dependencies "")
if(WINAND_AOSP_PREPARE_NATIVE)
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    get_filename_component(compiler_dir "${CMAKE_CXX_COMPILER}" DIRECTORY)
    find_program(WINAND_FS_OBJDUMP NAMES llvm-objdump HINTS "${compiler_dir}" REQUIRED)
    file(GLOB aosp_native_dependencies CONFIGURE_DEPENDS
        "${CMAKE_CURRENT_LIST_DIR}/../winand_runtime/tools/*.py")
    if(WINAND_FIPS_LAYOUT_DIR)
        if(NOT IS_DIRECTORY "${WINAND_FIPS_LAYOUT_DIR}")
            message(FATAL_ERROR "WINAND_FIPS_LAYOUT_DIR must refer to a directory")
        endif()
        file(GLOB aosp_fips_layouts CONFIGURE_DEPENDS "${WINAND_FIPS_LAYOUT_DIR}/*.json")
        list(APPEND aosp_native_dependencies ${aosp_fips_layouts})
    endif()
endif()
set(aosp_image "${WINAND_AOSP_SYSTEM_IMAGE}")
set(aosp_input "${CMAKE_CURRENT_BINARY_DIR}/aosp-input.txt")
file(CONFIGURE OUTPUT "${aosp_input}"
    CONTENT "@WINAND_AOSP_SYSTEM_IMAGE@\n@WINAND_AOSP_IMAGE_NOTICES@\n@WINAND_AOSP_PREPARE_NATIVE@\n@WINAND_FIPS_LAYOUT_DIR@\n@WINAND_FS_OBJDUMP@\n@Python3_EXECUTABLE@\n@aosp_fips_layouts@\n" @ONLY)

set(FETCHCONTENT_BASE_DIR "${CMAKE_CURRENT_BINARY_DIR}/_deps")
set(WINAND_AOSP_DOWNLOAD_CACHE "${CMAKE_CURRENT_BINARY_DIR}/aosp-downloads"
    CACHE PATH "Directory containing cached Android image extraction tools")
function(winand_aosp_source url out)
    get_filename_component(filename "${url}" NAME)
    if(WINAND_AOSP_DOWNLOAD_CACHE AND EXISTS "${WINAND_AOSP_DOWNLOAD_CACHE}/${filename}")
        set("${out}" "${WINAND_AOSP_DOWNLOAD_CACHE}/${filename}" PARENT_SCOPE)
    else()
        set("${out}" "${url}" PARENT_SCOPE)
    endif()
endfunction()

winand_aosp_source("https://github.com/sekaiacg/erofs-tools/releases/download/v1.9.4-261112/erofs-tools-v1.9.4-gf36cadb5-261112-Cygwin_x86_64.zip" erofs_source)

FetchContent_Declare(aosp_erofs_tools
    URL "${erofs_source}"
    URL_HASH SHA256=6df4e2c29a1ad1dc681c4bb02c0f4ae3986a5090638b5e2ad246fbf59c272504
    TLS_VERIFY TRUE
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    SOURCE_SUBDIR _winand_no_cmake_project
)

# These files are opened as archives or used as portable tools. No installer runs.
function(winand_aosp_download url filename sha256)
    winand_aosp_source("${url}" source)
    if(IS_ABSOLUTE "${source}")
        file(SHA256 "${source}" hash)
        if(NOT hash STREQUAL sha256)
            message(FATAL_ERROR "Unexpected checksum for ${source}")
        endif()
        file(COPY_FILE "${source}" "${filename}" ONLY_IF_DIFFERENT)
        return()
    endif()
    file(DOWNLOAD "${source}" "${filename}"
        EXPECTED_HASH "SHA256=${sha256}"
        TLS_VERIFY ON
        STATUS status
    )
    list(GET status 0 code)
    if(NOT code EQUAL 0)
        list(GET status 1 reason)
        message(FATAL_ERROR "Could not fetch an Android image tool: ${reason}")
    endif()
endfunction()

FetchContent_MakeAvailable(aosp_erofs_tools)
set(aosp_tools "${CMAKE_CURRENT_BINARY_DIR}/aosp-tools")
file(MAKE_DIRECTORY "${aosp_tools}")
winand_aosp_download("https://github.com/ip7z/7zip/releases/download/26.06/7zr.exe"
    "${aosp_tools}/7zr.exe" e80db2dad715a6c5adabe292d31ed54e11f4e9b99ca349827b50573b175891bc)
winand_aosp_download("https://github.com/ip7z/7zip/releases/download/26.06/7z2606-x64.exe"
    "${aosp_tools}/7z2606-x64.exe" 9b697f65ecc2d9b0152f5ee96d72dde522a7827690349d9307935dacf40f42ec)

add_executable(winand_unpack_system "${CMAKE_CURRENT_LIST_DIR}/../tools/unpack_system.cpp")
winand_apply_defaults(winand_unpack_system)
target_link_libraries(winand_unpack_system PRIVATE winand_common)

set(aosp_stage "${CMAKE_CURRENT_BINARY_DIR}/system")
set(aosp_stamp "${aosp_stage}/.winand-aosp-prebuilts")
set(aosp_script "${CMAKE_CURRENT_LIST_DIR}/StageAospPrebuilts.cmake")
add_custom_command(
    OUTPUT "${aosp_stamp}"
    BYPRODUCTS "${aosp_stage}/framework/framework.jar"
    COMMAND "${CMAKE_COMMAND}"
        "-DIMAGE=${aosp_image}"
        "-DUNPACK_SYSTEM=$<TARGET_FILE:winand_unpack_system>"
        "-DIMAGE_NOTICES=${WINAND_AOSP_IMAGE_NOTICES}"
        "-DOUTPUT=${aosp_stage}"
        "-DEROFS=${aosp_erofs_tools_SOURCE_DIR}/fsck.erofs.exe"
        "-DSEVEN_ZR=${aosp_tools}/7zr.exe"
        "-DSEVEN_Z_INSTALLER=${aosp_tools}/7z2606-x64.exe"
        "-DPREPARE_NATIVE=${WINAND_AOSP_PREPARE_NATIVE}"
        "-DPYTHON=${Python3_EXECUTABLE}"
        "-DOBJDUMP=${WINAND_FS_OBJDUMP}"
        "-DFIPS_LAYOUT_DIR=${WINAND_FIPS_LAYOUT_DIR}"
        -P "${aosp_script}"
    DEPENDS winand_unpack_system "${aosp_image}" "${aosp_script}" "${aosp_input}"
        ${WINAND_AOSP_IMAGE_NOTICES} ${aosp_native_dependencies}
        "${aosp_erofs_tools_SOURCE_DIR}/fsck.erofs.exe" "${aosp_tools}/7zr.exe" "${aosp_tools}/7z2606-x64.exe"
    COMMENT "Staging x86-64 AOSP framework libraries and ART APEX"
    VERBATIM
)
set(aosp_bin "${CMAKE_CURRENT_BINARY_DIR}/bin/android")
set(aosp_bin_files "")
set(aosp_sources "")
foreach(name IN ITEMS libart libartbase libartpalette libdexfile libjavacore libopenjdk libopenjdkjvm
                      libnativehelper libnativeloader libsigchain libc++ liblz4 liblzma)
    list(APPEND aosp_sources "apex/com.android.art/lib64/${name}.so")
endforeach()
foreach(name IN ITEMS libandroidfw libhwui libsqlite libz libcrypto libssl libnativewindow libbinder liblog libbase)
    list(APPEND aosp_sources "lib64/${name}.so")
endforeach()
foreach(path IN LISTS aosp_sources)
    get_filename_component(filename "${path}" NAME)
    set(destination "${aosp_bin}/${filename}")
    if(destination IN_LIST aosp_bin_files)
        message(FATAL_ERROR "Duplicate staged Android library filename: ${filename}")
    endif()
    list(APPEND aosp_bin_files "${destination}")
    set(copy_script "${CMAKE_CURRENT_LIST_DIR}/CopyAospLibrary.cmake")
    add_custom_command(OUTPUT "${destination}"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${aosp_bin}"
        COMMAND "${CMAKE_COMMAND}" "-DSOURCE=${aosp_stage}/${path}" "-DDESTINATION=${destination}"
            -P "${copy_script}"
        DEPENDS "${aosp_stamp}" "${CMAKE_CURRENT_LIST_FILE}" "${copy_script}"
        VERBATIM)
endforeach()
add_custom_target(aosp_prebuilts ALL DEPENDS "${aosp_stamp}" ${aosp_bin_files})
