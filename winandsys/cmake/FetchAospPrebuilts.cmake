include(FetchContent)

set(WINAND_AOSP_IMAGE_NOTICES "" CACHE FILEPATH "Optional notices from the AOSP image build")
set(WINAND_AOSP_CI_BRANCH "aosp-android-latest-release" CACHE STRING "AOSP CI branch used for automatic image downloads")
set(WINAND_AOSP_CI_TARGET "aosp_cf_x86_64_only_phone-userdebug" CACHE STRING "AOSP CI x86-64 Cuttlefish build target")
set(WINAND_AOSP_CI_BUILD_ID "17087704" CACHE STRING
    "Pinned Android 17 AOSP CI build ID; empty selects the latest completed branch build")
if(DEFINED ENV{LOCALAPPDATA} AND NOT "$ENV{LOCALAPPDATA}" STREQUAL "")
    set(aosp_cache_default "$ENV{LOCALAPPDATA}/WinAnd/aosp-cache")
else()
    set(aosp_cache_default "${CMAKE_BINARY_DIR}/_cache/aosp")
endif()
set(WINAND_AOSP_CACHE_DIR "${aosp_cache_default}" CACHE PATH
    "Persistent cache for extracted AOSP system images (survives CMake clean)")
if("${WINAND_AOSP_CI_TARGET}" STREQUAL "gsi_x86_64-userdebug")
    set(WINAND_AOSP_CI_TARGET "aosp_cf_x86_64_only_phone-userdebug" CACHE STRING
        "AOSP CI x86-64 Cuttlefish build target" FORCE)
endif()
if(WINAND_AOSP_SYSTEM_IMAGE)
    if(NOT EXISTS "${WINAND_AOSP_SYSTEM_IMAGE}" OR IS_DIRECTORY "${WINAND_AOSP_SYSTEM_IMAGE}")
        message(FATAL_ERROR "WINAND_AOSP_SYSTEM_IMAGE must refer to a local system.img file")
    endif()
    set(aosp_image "${WINAND_AOSP_SYSTEM_IMAGE}")
    set(aosp_download_metadata_argument "")
    set(aosp_download_metadata_dependency "")
else()
    set(aosp_download_dir "${CMAKE_CURRENT_BINARY_DIR}/aosp-downloads")
    file(MAKE_DIRECTORY "${aosp_download_dir}")
    set(aosp_image "${aosp_download_dir}/${WINAND_AOSP_CI_BRANCH}/${WINAND_AOSP_CI_TARGET}/system.img")
    set(aosp_image_request "${aosp_download_dir}/requested-image.txt")
    set(aosp_image_request_content
        "${WINAND_AOSP_CI_BRANCH}\n${WINAND_AOSP_CI_TARGET}\n${WINAND_AOSP_CI_BUILD_ID}\n")
    set(aosp_existing_image_request "")
    if(EXISTS "${aosp_image_request}")
        file(READ "${aosp_image_request}" aosp_existing_image_request)
    endif()
    if(NOT "${aosp_existing_image_request}" STREQUAL "${aosp_image_request_content}")
        file(WRITE "${aosp_image_request}" "${aosp_image_request_content}")
    endif()
    set(aosp_download_metadata_argument "-DIMAGE_SHA256_FILE=${aosp_image}.sha256")
    set(aosp_download_metadata_dependency "${aosp_image}.download.stamp")
    add_custom_command(OUTPUT "${aosp_download_metadata_dependency}"
        COMMAND "${CMAKE_COMMAND}"
            "-DBRANCH=${WINAND_AOSP_CI_BRANCH}"
            "-DTARGET=${WINAND_AOSP_CI_TARGET}"
            "-DBUILD_ID=${WINAND_AOSP_CI_BUILD_ID}"
            "-DOUTPUT=${aosp_image}"
            -P "${CMAKE_CURRENT_LIST_DIR}/DownloadAospSystemImage.cmake"
        COMMAND "${CMAKE_COMMAND}" -E touch "${aosp_download_metadata_dependency}"
        DEPENDS "${CMAKE_CURRENT_LIST_DIR}/DownloadAospSystemImage.cmake" "${aosp_image_request}"
        COMMENT "Downloading x86-64 AOSP Cuttlefish image ${WINAND_AOSP_CI_BUILD_ID} from ${WINAND_AOSP_CI_BRANCH}"
        VERBATIM)
endif()
if(WINAND_AOSP_IMAGE_NOTICES AND (NOT EXISTS "${WINAND_AOSP_IMAGE_NOTICES}" OR
   IS_DIRECTORY "${WINAND_AOSP_IMAGE_NOTICES}"))
    message(FATAL_ERROR "WINAND_AOSP_IMAGE_NOTICES must refer to a notices file")
endif()
set(aosp_art_override_arguments "")
set(aosp_art_override_dependencies "")
set(aosp_art_dir "")
set(aosp_art_validator "")
if(WINAND_UNPATCHED_ART_DIR)
    get_filename_component(aosp_art_dir "${WINAND_UNPATCHED_ART_DIR}" ABSOLUTE)
    set(aosp_art_validator "${CMAKE_CURRENT_LIST_DIR}/ValidateUnpatchedArt.cmake")
    set(aosp_art_override_arguments "-DUNPATCHED_ART_LIBRARY=${aosp_art_dir}/libart.so")
    message(STATUS "Using pinned unpatched ART artifacts")
endif()
if(aosp_art_dir)
    if(WINAND_UNPATCHED_ART_DIR)
        execute_process(COMMAND "${CMAKE_COMMAND}"
            "-DART_DIR=${aosp_art_dir}" -P "${aosp_art_validator}"
            RESULT_VARIABLE validation_result)
        if(NOT validation_result EQUAL 0)
            message(FATAL_ERROR "WINAND_UNPATCHED_ART_DIR failed provenance, checksum, or ELF validation")
        endif()
    endif()
    set(aosp_art_override_dependencies "${aosp_art_dir}/libart.so")
    set(aosp_linux_tools "${CMAKE_CURRENT_BINARY_DIR}/aosp-tools/linux-x86")
    file(MAKE_DIRECTORY "${aosp_linux_tools}")
    foreach(artifact IN ITEMS dex2oat BUILD-METADATA.txt SHA256SUMS AOSP-ART-LICENSE AOSP-ART-NOTICE)
        file(COPY_FILE "${aosp_art_dir}/${artifact}" "${aosp_linux_tools}/${artifact}" ONLY_IF_DIFFERENT)
    endforeach()
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
        "${aosp_art_dir}/libart.so" "${aosp_art_dir}/dex2oat"
        "${aosp_art_dir}/BUILD-METADATA.txt" "${aosp_art_dir}/SHA256SUMS"
        "${aosp_art_dir}/AOSP-ART-LICENSE" "${aosp_art_dir}/AOSP-ART-NOTICE"
        "${aosp_art_validator}")
endif()
option(WINAND_AOSP_PREPARE_NATIVE "Prepare and verify native AOT artifacts while staging AOSP" ON)
set(WINAND_FIPS_LAYOUT_DIR "" CACHE PATH "Matching BoringCrypto layouts named by original ELF SHA-256")
set(aosp_native_dependencies "")
if(WINAND_AOSP_PREPARE_NATIVE)
    get_filename_component(compiler_dir "${CMAKE_CXX_COMPILER}" DIRECTORY)
    find_program(WINAND_FS_OBJDUMP NAMES llvm-objdump HINTS "${compiler_dir}" REQUIRED)
    set(aosp_native_dependencies winand_native_prep "${WINAND_FS_OBJDUMP}")
    if(WINAND_FIPS_LAYOUT_DIR)
        if(NOT IS_DIRECTORY "${WINAND_FIPS_LAYOUT_DIR}")
            message(FATAL_ERROR "WINAND_FIPS_LAYOUT_DIR must refer to a directory")
        endif()
        file(GLOB aosp_fips_layouts CONFIGURE_DEPENDS "${WINAND_FIPS_LAYOUT_DIR}/*.bin")
        list(APPEND aosp_native_dependencies ${aosp_fips_layouts})
    endif()
endif()
set(aosp_input "${CMAKE_CURRENT_BINARY_DIR}/aosp-input.txt")
file(CONFIGURE OUTPUT "${aosp_input}"
    CONTENT "@WINAND_AOSP_SYSTEM_IMAGE@\n@WINAND_AOSP_IMAGE_NOTICES@\n@WINAND_AOSP_PREPARE_NATIVE@\n@WINAND_FIPS_LAYOUT_DIR@\n@WINAND_FS_OBJDUMP@\n@WINAND_AOSP_CACHE_DIR@\n@aosp_fips_layouts@\n" @ONLY)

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
set(aosp_stamp "${CMAKE_CURRENT_BINARY_DIR}/aosp-stage.stamp")
set(aosp_image_dependency "${aosp_image}")
if(aosp_download_metadata_dependency)
    set(aosp_image_dependency "${aosp_download_metadata_dependency}")
endif()
set(aosp_script "${CMAKE_CURRENT_LIST_DIR}/StageAospPrebuilts.cmake")
if(WINAND_AOSP_PREPARE_NATIVE)
    if(CMAKE_GENERATOR MATCHES "Ninja")
        set(aosp_ninja "${CMAKE_MAKE_PROGRAM}")
    else()
        find_program(aosp_ninja NAMES ninja REQUIRED)
    endif()
endif()
add_custom_command(
    OUTPUT "${aosp_stamp}"
        "${aosp_stage}/.winand-aosp-system-image.sha256"
        "${aosp_stage}/.winand-aosp-generation"
        "${aosp_stage}/etc/NOTICE.xml.gz"
    COMMAND "${CMAKE_COMMAND}"
        "-DIMAGE=${aosp_image}"
        ${aosp_download_metadata_argument}
        "-DUNPACK_SYSTEM=$<TARGET_FILE:winand_unpack_system>"
        "-DIMAGE_NOTICES=${WINAND_AOSP_IMAGE_NOTICES}"
        "-DCACHE_DIR=${WINAND_AOSP_CACHE_DIR}"
        "-DOUTPUT=${aosp_stage}"
        "-DEROFS=${aosp_erofs_tools_SOURCE_DIR}/fsck.erofs.exe"
        "-DSEVEN_ZR=${aosp_tools}/7zr.exe"
        "-DSEVEN_Z_INSTALLER=${aosp_tools}/7z2606-x64.exe"
        "-DPREPARE_NATIVE=${WINAND_AOSP_PREPARE_NATIVE}"
        "-DNINJA=${aosp_ninja}"
        "-DOBJDUMP=${WINAND_FS_OBJDUMP}"
        "-DNATIVE_PREP=$<TARGET_FILE:winand_native_prep>"
        "-DFIPS_LAYOUT_DIR=${WINAND_FIPS_LAYOUT_DIR}"
        ${aosp_art_override_arguments}
        -P "${aosp_script}"
    COMMAND "${CMAKE_COMMAND}" -E touch "${aosp_stamp}"
    DEPENDS winand_unpack_system winand_native_prep "${aosp_image_dependency}" "${aosp_script}" "${aosp_input}"
        "${CMAKE_CURRENT_LIST_DIR}/PrepareAospLibrary.cmake"
        "${CMAKE_CURRENT_LIST_DIR}/AospExtractionCacheKey.cmake"
        "${CMAKE_CURRENT_LIST_DIR}/AospPreparedCache.cmake"
        "${CMAKE_CURRENT_LIST_DIR}/AospProcessRetry.cmake"
        "${CMAKE_CURRENT_LIST_DIR}/RestoreBootVdexAliases.cmake"
        "${CMAKE_CURRENT_LIST_DIR}/ValidateUnpatchedArt.cmake"
        "${CMAKE_CURRENT_LIST_DIR}/RemoveAospReparsePoints.ps1"
        ${WINAND_AOSP_IMAGE_NOTICES} ${aosp_art_override_dependencies} ${aosp_native_dependencies}
        "${aosp_erofs_tools_SOURCE_DIR}/fsck.erofs.exe" "${aosp_tools}/7zr.exe" "${aosp_tools}/7z2606-x64.exe"
    COMMENT "Staging x86-64 AOSP framework libraries and ART APEX"
    USES_TERMINAL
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
if(WINAND_AOSP_IMAGE_NOTICES)
    get_filename_component(aosp_notice_name "${WINAND_AOSP_IMAGE_NOTICES}" NAME)
    set(aosp_notice_copy "${aosp_bin}/${aosp_notice_name}")
    add_custom_command(OUTPUT "${aosp_notice_copy}"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${aosp_bin}"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "${WINAND_AOSP_IMAGE_NOTICES}" "${aosp_notice_copy}"
        DEPENDS "${aosp_stamp}" "${WINAND_AOSP_IMAGE_NOTICES}"
        VERBATIM)
    list(APPEND aosp_bin_files "${aosp_notice_copy}")
endif()
set(aosp_notice_marker "${aosp_bin}/.winand-aosp-notices")
set(aosp_notice_script "${CMAKE_CURRENT_LIST_DIR}/CopyAospNotices.cmake")
add_custom_command(OUTPUT "${aosp_notice_marker}"
    COMMAND "${CMAKE_COMMAND}"
        "-DSOURCE_DIR=${aosp_stage}"
        "-DDESTINATION=${aosp_bin}"
        "-DMARKER=${aosp_notice_marker}"
        -P "${aosp_notice_script}"
    DEPENDS "${aosp_stamp}" "${aosp_notice_script}"
    VERBATIM)
list(APPEND aosp_bin_files "${aosp_notice_marker}")
# Capture the canonical framework snapshot from this build's staged image.
# The generated bundle lives only in the build tree, alongside the staged
# Android libraries. The system-tree copy is used by app preparation/runtime.
set(aosp_framework_bundle_cache "${aosp_bin}/framework-bundle.bin")
set(aosp_framework_bundle "${aosp_stage}/framework-bundle.bin")
set(aosp_framework_bundle_manifest "${aosp_framework_bundle_cache}.manifest")
set(aosp_framework_bundle_script
    "${CMAKE_CURRENT_LIST_DIR}/CaptureFrameworkBundle.cmake")
add_custom_command(OUTPUT "${aosp_framework_bundle_cache}"
        "${aosp_framework_bundle_manifest}"
    COMMAND "${CMAKE_COMMAND}"
        "-DWORKER=$<TARGET_FILE:winand_aot_worker>"
        "-DBRIDGE=$<TARGET_FILE:winand_art_bridge>"
        "-DBIONIC=$<TARGET_FILE:libbionic-win>"
        "-DFRAMEWORK=$<TARGET_FILE:winand_framework>"
        "-DUNWINDER=${CMAKE_CURRENT_BINARY_DIR}/bin/android/libwinand-unwind.so"
        "-DUNWINDER_PLAN=${CMAKE_CURRENT_BINARY_DIR}/bin/android/libwinand-unwind.so.winand-tls.bin"
        "-DSYSTEM_ROOT=${aosp_stage}"
        "-DSOURCE_ROOT=${PROJECT_SOURCE_DIR}"
        "-DBINARY_ROOT=${PROJECT_BINARY_DIR}"
        "-DOUTPUT=${aosp_framework_bundle_cache}"
        -P "${aosp_framework_bundle_script}"
    DEPENDS "${aosp_stamp}" ${aosp_bin_files} winand_aot_worker
        winand_art_bridge libbionic-win winand_framework
        "${CMAKE_CURRENT_BINARY_DIR}/bin/android/libwinand-unwind.so"
        "${CMAKE_CURRENT_BINARY_DIR}/bin/android/libwinand-unwind.so.winand-tls.bin"
        "${aosp_framework_bundle_script}"
    COMMENT "Capturing the Android framework bundle into the WinAndSys build cache"
    USES_TERMINAL
    VERBATIM)
add_custom_command(OUTPUT "${aosp_framework_bundle}"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different
        "${aosp_framework_bundle_cache}" "${aosp_framework_bundle}"
    DEPENDS "${aosp_framework_bundle_cache}"
    VERBATIM)
list(APPEND aosp_bin_files "${aosp_framework_bundle_cache}"
    "${aosp_framework_bundle_manifest}" "${aosp_framework_bundle}")
add_custom_target(aosp_prebuilts ALL DEPENDS "${aosp_stamp}" ${aosp_bin_files})
add_executable(winand_framework_bundle_capture_test_worker
    "${CMAKE_CURRENT_LIST_DIR}/../winand_runtime/tests/framework_bundle_capture_worker.cpp")
winand_apply_defaults(winand_framework_bundle_capture_test_worker)
add_test(NAME winandsys.framework_bundle_capture_cache
    COMMAND "${CMAKE_COMMAND}"
        "-DCMAKE_COMMAND=${CMAKE_COMMAND}"
        "-DWORKER=$<TARGET_FILE:winand_framework_bundle_capture_test_worker>"
        "-DCAPTURE_SCRIPT=${CMAKE_CURRENT_LIST_DIR}/CaptureFrameworkBundle.cmake"
        "-DTEST_ROOT=${CMAKE_CURRENT_BINARY_DIR}/framework-bundle-capture-test"
        "-DSOURCE_ROOT=${PROJECT_SOURCE_DIR}"
        "-DBINARY_ROOT=${PROJECT_BINARY_DIR}"
        -P "${CMAKE_CURRENT_LIST_DIR}/../tests/framework_bundle_capture_test.cmake")
add_test(NAME winandsys.aosp_extraction_cache_key
    COMMAND "${CMAKE_COMMAND}"
        "-DTEST_ROOT=${CMAKE_CURRENT_BINARY_DIR}/aosp-extraction-cache-key-test"
        -P "${CMAKE_CURRENT_LIST_DIR}/../tests/aosp_extraction_cache_key_test.cmake")
add_test(NAME winandsys.aosp_process_retry
    COMMAND "${CMAKE_COMMAND}"
        "-DTEST_ROOT=${CMAKE_CURRENT_BINARY_DIR}/aosp-process-retry-test"
        -P "${CMAKE_CURRENT_LIST_DIR}/../tests/aosp_process_retry_test.cmake")
add_test(NAME winandsys.aosp_prepared_cache
    COMMAND "${CMAKE_COMMAND}"
        "-DTEST_ROOT=${CMAKE_CURRENT_BINARY_DIR}/aosp-prepared-cache-test"
        -P "${CMAKE_CURRENT_LIST_DIR}/../tests/aosp_prepared_cache_test.cmake")
add_test(NAME winandsys.aosp_boot_vdex_aliases
    COMMAND "${CMAKE_COMMAND}"
        "-DTEST_ROOT=${CMAKE_CURRENT_BINARY_DIR}/aosp-boot-vdex-aliases-test"
        -P "${CMAKE_CURRENT_LIST_DIR}/../tests/aosp_boot_vdex_aliases_test.cmake")
