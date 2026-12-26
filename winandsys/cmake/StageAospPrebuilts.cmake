cmake_minimum_required(VERSION 3.24)
include("${CMAKE_CURRENT_LIST_DIR}/AospProcessRetry.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/AospPreparedCache.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/RestoreBootVdexAliases.cmake")

function(extract_ext4 image destination)
    # Extract regular files first. Android symlinks can refer to other
    # partitions or use filesystem paths that have no meaning on Windows.
    execute_process(COMMAND "${seven_zip}" l -slt -sccUTF-8 "${image}" ${ARGN}
        OUTPUT_VARIABLE listing COMMAND_ERROR_IS_FATAL ANY)
    string(REPLACE "\r\n" "\n" listing "${listing}")
    string(REPLACE ";" "\\;" listing "${listing}")
    string(REPLACE "\n" ";" lines "${listing}")
    set(excluded "")
    set(boot_links "")
    foreach(line IN LISTS lines)
        if(line MATCHES "^Path = (.+)$")
            set(entry "${CMAKE_MATCH_1}")
        elseif(line MATCHES "^Symbolic Link = (.+)$")
            set(target "${CMAKE_MATCH_1}")
            string(REPLACE "\\" "/" entry "${entry}")
            string(REPLACE "\\" "/" target "${target}")
            string(APPEND excluded "${entry}\n")
            if(entry MATCHES "(^|/)(framework|javalib)/x86_64/boot[-a-zA-Z0-9.]*\\.vdex$" AND
               target MATCHES "^\\.\\./boot[-a-zA-Z0-9.]*\\.vdex$")
                list(APPEND boot_links "${entry}")
            endif()
        endif()
    endforeach()
    set(exclude_args "")
    if(NOT excluded STREQUAL "")
        set(exclusions "${destination}.symlinks.txt")
        file(WRITE "${exclusions}" "${excluded}")
        list(APPEND exclude_args "-x@${exclusions}")
    endif()
    execute_process(COMMAND "${seven_zip}" x -y -bd -bso0 -scsUTF-8 "-o${destination}"
        "${image}" ${ARGN} ${exclude_args} COMMAND_ERROR_IS_FATAL ANY)
    foreach(entry IN LISTS boot_links)
        get_filename_component(directory "${destination}/${entry}" DIRECTORY)
        get_filename_component(name "${entry}" NAME)
        if(EXISTS "${directory}/../${name}")
            file(COPY_FILE "${directory}/../${name}" "${destination}/${entry}")
        endif()
    endforeach()
endfunction()

function(extract_image image destination)
    file(MAKE_DIRECTORY "${destination}")
    file(READ "${image}" erofs_magic OFFSET 1024 LIMIT 4 HEX)
    file(READ "${image}" ext_magic OFFSET 1080 LIMIT 2 HEX)
    if(erofs_magic STREQUAL "e2e1f5e0")
        get_filename_component(erofs_directory "${EROFS}" DIRECTORY)
        if(NOT EXISTS "${EROFS}" OR NOT EXISTS "${erofs_directory}/cygwin1.dll")
            message(FATAL_ERROR
                "The EROFS extractor and its Cygwin runtime must be staged together: ${EROFS}")
        endif()
        winand_execute_with_dll_init_retry("fsck.erofs extraction" "${erofs_directory}"
            "${EROFS}" -d0 --no-preserve "--extract=${destination}" "${image}")
    elseif(ext_magic STREQUAL "53ef")
        extract_ext4("${image}" "${destination}" ${ARGN})
    else()
        message(FATAL_ERROR "Unsupported Android filesystem image: ${image}")
    endif()
    restore_boot_vdex_aliases("${destination}")
endfunction()

# Keep staging beside the destination so a successful publish is a rename.
get_filename_component(output_name "${OUTPUT}" NAME)
if(NOT IS_ABSOLUTE "${OUTPUT}" OR NOT output_name STREQUAL "system")
    message(FATAL_ERROR "Expected an absolute Android system staging directory")
endif()
file(SHA256 "${IMAGE}" image_sha256)
set(fips_symbols_viewer_url "")
if(PREPARE_NATIVE AND EXISTS "${IMAGE}.build-id")
    file(STRINGS "${IMAGE}.build-id" image_build_metadata LIMIT_COUNT 3)
    list(LENGTH image_build_metadata image_build_metadata_count)
    if(image_build_metadata_count LESS 3)
        message(FATAL_ERROR "Downloaded AOSP image has incomplete build metadata")
    endif()
    list(GET image_build_metadata 0 image_branch)
    list(GET image_build_metadata 1 image_target)
    list(GET image_build_metadata 2 image_build_id)
    if(NOT image_branch MATCHES "^[A-Za-z0-9_.-]+$" OR
       NOT image_target MATCHES "^[A-Za-z0-9_.-]+$" OR
       NOT image_build_id MATCHES "^[0-9]+$")
        message(FATAL_ERROR "Downloaded AOSP image has invalid CI build metadata")
    endif()
    string(REGEX REPLACE "-(userdebug|user|eng)$" "" image_product "${image_target}")
    if(image_product STREQUAL image_target)
        message(FATAL_ERROR "Downloaded AOSP CI target has no build variant suffix")
    endif()
    set(fips_symbols_viewer_url
        "https://ci.android.com/builds/submitted/${image_build_id}/${image_target}/latest/${image_product}-symbols-${image_build_id}.zip")
endif()
if(IMAGE_SHA256_FILE)
    if(NOT EXISTS "${IMAGE_SHA256_FILE}")
        message(FATAL_ERROR "Downloaded AOSP image is missing its recorded SHA-256")
    endif()
    file(STRINGS "${IMAGE_SHA256_FILE}" expected_image_sha256 LIMIT_COUNT 1)
    string(LENGTH "${expected_image_sha256}" expected_hash_length)
    if(NOT expected_hash_length EQUAL 64 OR
       NOT expected_image_sha256 MATCHES "^[0-9a-fA-F]+$" OR
       NOT image_sha256 STREQUAL expected_image_sha256)
        message(FATAL_ERROR "Downloaded AOSP image does not match its recorded SHA-256")
    endif()
endif()
if(EXISTS "${OUTPUT}" AND NOT EXISTS "${OUTPUT}/.winand-aosp-prebuilts")
    # Ninja creates output parent directories before running a custom command.
    file(GLOB_RECURSE existing LIST_DIRECTORIES FALSE "${OUTPUT}/*")
    if(existing)
        message(FATAL_ERROR "The Android staging directory already exists and is not managed by this target")
    endif()
endif()
set(work "${OUTPUT}.extract")
if(NOT DEFINED CACHE_DIR OR "${CACHE_DIR}" STREQUAL "")
    message(FATAL_ERROR "CACHE_DIR is required for persistent AOSP extraction caching")
endif()
get_filename_component(CACHE_DIR "${CACHE_DIR}" ABSOLUTE)
file(MAKE_DIRECTORY "${CACHE_DIR}/extraction")
file(LOCK "${CACHE_DIR}/extraction.lock" GUARD PROCESS TIMEOUT 3600)
file(LOCK "${OUTPUT}.stage.lock" GUARD PROCESS TIMEOUT 0)
set(native_plan_cache "${CACHE_DIR}/native-plans")
file(MAKE_DIRECTORY "${native_plan_cache}")
file(LOCK "${CACHE_DIR}/native-plans.lock" GUARD PROCESS TIMEOUT 3600)
set(reparse_cleanup "${CMAKE_CURRENT_LIST_DIR}/RemoveAospReparsePoints.ps1")
include("${CMAKE_CURRENT_LIST_DIR}/AospExtractionCacheKey.cmake")
set(extraction_key_arguments
    IMAGE_SHA256 "${image_sha256}"
    CLEANUP_SOURCE "${reparse_cleanup}"
    UNPACK_SOURCE "${CMAKE_CURRENT_LIST_DIR}/../tools/unpack_system.cpp"
    PACKAGE_SOURCE "${CMAKE_CURRENT_LIST_DIR}/../../common/src/package_file.cpp"
    PACKAGE_HEADER "${CMAKE_CURRENT_LIST_DIR}/../../common/include/package_file.h"
    UNPACK_BINARY "${UNPACK_SYSTEM}"
    EROFS "${EROFS}"
    SEVEN_ZR "${SEVEN_ZR}"
    SEVEN_Z_INSTALLER "${SEVEN_Z_INSTALLER}")
if(IMAGE_NOTICES)
    list(APPEND extraction_key_arguments IMAGE_NOTICES "${IMAGE_NOTICES}")
endif()
winand_compute_aosp_extraction_cache_keys(extraction ${extraction_key_arguments})
set(extraction_key "${extraction_CURRENT}")
set(legacy_extraction_key "${extraction_LEGACY}")
set(extraction_cache "${CACHE_DIR}/extraction/${extraction_key}")
set(legacy_build_extraction_cache "${OUTPUT}.extraction-cache")
file(SHA256 "${CMAKE_CURRENT_LIST_DIR}/PrepareAospLibrary.cmake" worker_hash)
# Bump this only when the selected AOSP files, their staged paths, or the
# preparation policy changes. Cache orchestration edits do not change outputs.
set(staged_tree_policy_version 5)
set(stage_identity
	"${image_sha256}\n${extraction_key}\n${staged_tree_policy_version}\n${worker_hash}\n${PREPARE_NATIVE}\n${fips_symbols_viewer_url}")
if(PREPARE_NATIVE)
    if(NOT EXISTS "${NATIVE_PREP}" OR IS_DIRECTORY "${NATIVE_PREP}")
        message(FATAL_ERROR "Native plan cache requires winand_native_prep")
    endif()
    file(SHA256 "${NATIVE_PREP}" native_prep_sha256)
    string(APPEND stage_identity "\nnative-prep:${native_prep_sha256}")
endif()
if(UNPATCHED_ART_LIBRARY)
    if(NOT EXISTS "${UNPATCHED_ART_LIBRARY}" OR IS_DIRECTORY "${UNPATCHED_ART_LIBRARY}")
        message(FATAL_ERROR "UNPATCHED_ART_LIBRARY does not name a file")
    endif()
    file(SHA256 "${UNPATCHED_ART_LIBRARY}" unpatched_art_sha256)
    string(APPEND stage_identity "\nunpatched-art:${unpatched_art_sha256}")
endif()
foreach(input IN ITEMS "${EROFS}" "${SEVEN_ZR}" "${SEVEN_Z_INSTALLER}"
                       "${IMAGE_NOTICES}" "${OBJDUMP}")
    if(input AND EXISTS "${input}")
        file(SHA256 "${input}" input_hash)
        string(APPEND stage_identity "\n${input}\n${input_hash}")
    endif()
endforeach()
if(PREPARE_NATIVE)
    file(GLOB_RECURSE preparation_headers LIST_DIRECTORIES FALSE
        "${CMAKE_CURRENT_LIST_DIR}/../winand_runtime/include/*.h"
        "${CMAKE_CURRENT_LIST_DIR}/../winand_runtime/include/*.hpp"
        "${CMAKE_CURRENT_LIST_DIR}/../../winand/winand/include/*.h"
        "${CMAKE_CURRENT_LIST_DIR}/../../winand/winand/include/*.hpp"
        "${CMAKE_CURRENT_LIST_DIR}/../../winand/winand/src/*.h"
        "${CMAKE_CURRENT_LIST_DIR}/../../winand/winand/src/*.hpp"
        "${CMAKE_CURRENT_LIST_DIR}/../../common/include/*.h"
        "${CMAKE_CURRENT_LIST_DIR}/../../common/include/*.hpp")
    file(GLOB_RECURSE preparation_common_sources LIST_DIRECTORIES FALSE
        "${CMAKE_CURRENT_LIST_DIR}/../../common/src/*.c"
        "${CMAKE_CURRENT_LIST_DIR}/../../common/src/*.cpp")
    set(preparation_inputs ${preparation_headers} ${preparation_common_sources})
    list(APPEND preparation_inputs
            "${CMAKE_CURRENT_LIST_DIR}/../winand_runtime/CMakeLists.txt"
            "${CMAKE_CURRENT_LIST_DIR}/../../common/CMakeLists.txt"
            "${CMAKE_CURRENT_LIST_DIR}/../winand_runtime/tools/prepare_aot.cpp"
            "${CMAKE_CURRENT_LIST_DIR}/../winand_runtime/tools/aosp_symbol_archive.cpp"
            "${CMAKE_CURRENT_LIST_DIR}/../winand_runtime/src/guest_instruction_decoder.cpp"
            "${CMAKE_CURRENT_LIST_DIR}/../winand_runtime/src/guest_instruction_translation.cpp"
            "${CMAKE_CURRENT_LIST_DIR}/../winand_runtime/src/guest_segment_base_thunk.cpp"
            "${CMAKE_CURRENT_LIST_DIR}/../winand_runtime/src/guest_fips.cpp"
            "${CMAKE_CURRENT_LIST_DIR}/../../winand/winand/src/zip_inflate.cpp"
            "${CMAKE_CURRENT_LIST_DIR}/../../winand/winand/src/native_preparation.cpp"
            "${CMAKE_CURRENT_LIST_DIR}/../../common/src/package_file.cpp"
            "${CMAKE_CURRENT_LIST_DIR}/../../common/include/package_file.h")
    list(REMOVE_DUPLICATES preparation_inputs)
    list(SORT preparation_inputs)
    foreach(input IN LISTS preparation_inputs)
        if(NOT EXISTS "${input}")
            message(FATAL_ERROR "AOSP preparation source is missing: ${input}")
        endif()
        file(SHA256 "${input}" input_hash)
        string(APPEND stage_identity "\n${input}\n${input_hash}")
    endforeach()
endif()
if(FIPS_LAYOUT_DIR)
    file(GLOB layouts LIST_DIRECTORIES FALSE "${FIPS_LAYOUT_DIR}/*.bin")
    foreach(layout IN LISTS layouts)
        file(SHA256 "${layout}" layout_hash)
        string(APPEND stage_identity "\n${layout}\n${layout_hash}")
    endforeach()
endif()
string(SHA256 stage_key "${stage_identity}")
set(native_plan_policy_identity "${stage_identity}")
set(prepared_cache "${CACHE_DIR}/prepared/${stage_key}")
if(EXISTS "${OUTPUT}/.winand-aosp-generation" AND
   EXISTS "${OUTPUT}/.winand-aosp-prebuilts" AND EXISTS "${OUTPUT}/framework/framework.jar")
    file(READ "${OUTPUT}/.winand-aosp-generation" published_key)
    if(published_key STREQUAL stage_key)
        # A prior build may have published a complete tree before persistent
        # prepared-tree caching was introduced. Seed the external cache from
        # this verified generation so a later clean does not force AOT again.
        set(prepared_cache_metadata_matches FALSE)
        if(EXISTS "${prepared_cache}/format" AND EXISTS "${prepared_cache}/key")
            file(READ "${prepared_cache}/format" prepared_cache_format)
            file(READ "${prepared_cache}/key" prepared_cache_key)
            if(prepared_cache_format STREQUAL "1" AND prepared_cache_key STREQUAL stage_key)
                set(prepared_cache_metadata_matches TRUE)
            endif()
        endif()
        if(NOT prepared_cache_metadata_matches)
            message(STATUS "Caching the existing prepared AOSP system tree")
            winand_store_aosp_prepared_cache("${OUTPUT}" "${prepared_cache}" "${stage_key}")
        endif()
        message(STATUS "Reusing the prepared AOSP system tree")
        return()
    endif()
endif()
winand_validate_aosp_prepared_cache("${prepared_cache}" "${stage_key}" prepared_cache_valid)
set(cached_key "")
if(EXISTS "${work}/extracted.key" AND EXISTS "${work}/staged/framework/framework.jar")
    file(READ "${work}/extracted.key" cached_key)
endif()
if(prepared_cache_valid)
file(REMOVE_RECURSE "${work}")
    message(STATUS "Reusing the fully prepared AOSP system tree")
    file(MAKE_DIRECTORY "${work}")
    file(COPY "${prepared_cache}/staged" DESTINATION "${work}")
    file(MAKE_DIRECTORY "${work}/receipts")
    file(WRITE "${work}/extracted.key" "${stage_key}")
    set(prepared_cache_hit TRUE)
elseif(NOT cached_key STREQUAL stage_key)
file(REMOVE_RECURSE "${work}")
set(saved_extraction "")
if(EXISTS "${extraction_cache}/key" AND
   EXISTS "${extraction_cache}/staged/framework/framework.jar" AND
   EXISTS "${extraction_cache}/staged/apex/com.android.art/lib64/libart.so")
    file(READ "${extraction_cache}/key" saved_extraction)
endif()
if(EXISTS "${extraction_cache}" AND
   NOT saved_extraction STREQUAL extraction_key AND
   NOT saved_extraction STREQUAL legacy_extraction_key)
    file(REMOVE_RECURSE "${extraction_cache}")
    set(saved_extraction "")
endif()
if(NOT saved_extraction AND EXISTS "${legacy_build_extraction_cache}/key" AND
   EXISTS "${legacy_build_extraction_cache}/staged/framework/framework.jar" AND
   EXISTS "${legacy_build_extraction_cache}/staged/apex/com.android.art/lib64/libart.so")
    file(READ "${legacy_build_extraction_cache}/key" saved_extraction)
    if(saved_extraction STREQUAL extraction_key OR saved_extraction STREQUAL legacy_extraction_key)
        set(migration_cache "${CACHE_DIR}/extraction/.${extraction_key}.migration")
        file(REMOVE_RECURSE "${migration_cache}")
        file(MAKE_DIRECTORY "${migration_cache}")
        file(COPY "${legacy_build_extraction_cache}/staged" DESTINATION
            "${migration_cache}")
        file(WRITE "${migration_cache}/key" "${extraction_key}")
        file(RENAME "${migration_cache}" "${extraction_cache}")
        set(saved_extraction "${extraction_key}")
    endif()
endif()
if(saved_extraction STREQUAL extraction_key OR saved_extraction STREQUAL legacy_extraction_key)
    message(STATUS "Reusing the extracted AOSP system image")
    file(MAKE_DIRECTORY "${work}")
    file(COPY "${extraction_cache}/staged" DESTINATION "${work}")
    if(saved_extraction STREQUAL legacy_extraction_key)
        file(WRITE "${extraction_cache}/key.tmp" "${extraction_key}")
        file(RENAME "${extraction_cache}/key.tmp" "${extraction_cache}/key")
    endif()
else()
message(STATUS "Extracting the AOSP system image")
file(MAKE_DIRECTORY "${work}/tools" "${work}/staged/apex")
execute_process(COMMAND "${SEVEN_ZR}" x -y -bd -bso0 "-o${work}/tools" "${SEVEN_Z_INSTALLER}" 7z.exe 7z.dll
    COMMAND_ERROR_IS_FATAL ANY)
set(seven_zip "${work}/tools/7z.exe")
file(READ "${IMAGE}" gpt_magic OFFSET 512 LIMIT 8 HEX)
file(READ "${IMAGE}" sparse_magic LIMIT 4 HEX)
set(partition "${IMAGE}")
if(sparse_magic STREQUAL "3aff26ed")
    set(partition "${work}/unsparsed.img")
    execute_process(COMMAND "${UNPACK_SYSTEM}" "${IMAGE}" "${partition}" COMMAND_ERROR_IS_FATAL ANY)
endif()
file(READ "${partition}" super_magic OFFSET 4096 LIMIT 4 HEX)
if(super_magic STREQUAL "67446c61" OR gpt_magic STREQUAL "4546492050415254")
    set(container "${partition}")
    set(partition "${work}/system-partition.img")
    execute_process(COMMAND "${UNPACK_SYSTEM}" "${container}" "${partition}" COMMAND_ERROR_IS_FATAL ANY)
endif()
extract_image("${partition}" "${work}/partition"
    "system/framework*" "system/lib64*" "system/etc*" "system/fonts*" "system/apex*" "system/build.prop"
    "framework*" "lib64*" "etc*" "fonts*" "apex*" "build.prop"
    "system/app/Google*" "system/priv-app/Google*" "system/priv-app/PrebuiltGmsCore*"
    "system/priv-app/Phonesky*" "app/Google*" "priv-app/Google*"
    "priv-app/PrebuiltGmsCore*" "priv-app/Phonesky*")

# System-as-root images place the Android system tree under /system.
set(system "${work}/partition/system")
if(NOT EXISTS "${system}/framework/framework.jar")
    set(system "${work}/partition")
endif()
if(NOT EXISTS "${system}/framework/framework.jar")
    message(FATAL_ERROR "Android system image does not contain framework/framework.jar")
endif()
file(GLOB google_components LIST_DIRECTORIES TRUE
    "${system}/app/Google*" "${system}/priv-app/Google*"
    "${system}/priv-app/PrebuiltGmsCore*" "${system}/priv-app/Phonesky*")
if(google_components)
    message(FATAL_ERROR "Google components found in AOSP input: ${google_components}")
endif()

# Keep the system framework and native libraries from the same AOSP build.
foreach(path IN ITEMS framework lib64 etc fonts)
    if(IS_DIRECTORY "${system}/${path}")
        file(RENAME "${system}/${path}" "${work}/staged/${path}")
    endif()
endforeach()
if(IMAGE_NOTICES)
    get_filename_component(notice_name "${IMAGE_NOTICES}" NAME)
    file(COPY_FILE "${IMAGE_NOTICES}" "${work}/staged/${notice_name}")
endif()
if(EXISTS "${system}/build.prop")
    file(COPY "${system}/build.prop" DESTINATION "${work}/staged")
endif()

function(stage_apex name)
    set(destination "${work}/staged/apex/${name}")
    set(archive "")
    foreach(candidate IN ITEMS "${system}/apex/${name}.apex" "${system}/apex/${name}.capex")
        if(EXISTS "${candidate}")
            set(archive "${candidate}")
            break()
        endif()
    endforeach()
    if(archive)
        set(temp "${work}/${name}-apex")
        file(MAKE_DIRECTORY "${temp}")
        if(archive MATCHES "\\.capex$")
            file(ARCHIVE_EXTRACT INPUT "${archive}" DESTINATION "${temp}" PATTERNS original_apex)
            set(archive "${temp}/original_apex")
        endif()
        file(ARCHIVE_EXTRACT INPUT "${archive}" DESTINATION "${temp}" PATTERNS apex_payload.img)
        if(NOT EXISTS "${temp}/apex_payload.img")
            message(FATAL_ERROR "${name} does not contain apex_payload.img")
        endif()
        extract_image("${temp}/apex_payload.img" "${destination}" ${ARGN})
    elseif(IS_DIRECTORY "${system}/apex/${name}")
        file(RENAME "${system}/apex/${name}" "${destination}")
    endif()
endfunction()

# Keep the original APEX archives alongside the extracted guest files.
file(GLOB modules "${system}/apex/*.apex" "${system}/apex/*.capex")
foreach(module IN LISTS modules)
    get_filename_component(name "${module}" NAME)
    if(name MATCHES "^com\\.google\\.")
        message(FATAL_ERROR "Google APEX found in AOSP input: ${name}")
    endif()
endforeach()
stage_apex(com.android.art)
stage_apex(com.android.i18n)
stage_apex(com.android.conscrypt)
stage_apex(com.android.tethering)
foreach(module IN ITEMS adservices appsearch bt configinfrastructure crashrecovery
        devicelock healthfitness ipsec media mediaprovider nfcservices npumanager
        ondevicepersonalization permission profiling scheduling sdkext
        telephonycore uprobestats uwb virt webapp wifi)
    stage_apex(com.android.${module} "javalib/*.jar")
endforeach()
stage_apex(com.android.os.statsd "javalib/*.jar" "lib64/*.so")
if(NOT EXISTS "${work}/staged/apex/com.android.os.statsd/lib64/libstats_jni.so")
    message(FATAL_ERROR "The statsd APEX is missing lib64/libstats_jni.so required by Android StatsLog")
endif()
if(NOT EXISTS "${work}/staged/fonts/Roboto-Regular.ttf")
    message(FATAL_ERROR "The AOSP system image is missing fonts/Roboto-Regular.ttf required by Typeface initialization")
endif()
set(art "${work}/staged/apex/com.android.art")
if(NOT IS_DIRECTORY "${art}")
    message(FATAL_ERROR "Android system image does not contain the ART APEX")
endif()
foreach(module IN LISTS modules)
    get_filename_component(name "${module}" NAME)
    file(RENAME "${module}" "${work}/staged/apex/${name}")
endforeach()

foreach(required IN ITEMS lib64/libart.so javalib/core-oj.jar)
    if(NOT EXISTS "${art}/${required}")
        message(FATAL_ERROR "ART APEX is missing ${required}")
    endif()
endforeach()
file(READ "${art}/lib64/libart.so" elf_identity LIMIT 6 HEX)
file(READ "${art}/lib64/libart.so" elf_machine OFFSET 18 LIMIT 2 HEX)
if(NOT elf_identity STREQUAL "7f454c460201" OR NOT elf_machine STREQUAL "3e00")
    message(FATAL_ERROR "The AOSP image must contain x86-64 ELF libart.so")
endif()
file(GLOB_RECURSE boot_images LIST_DIRECTORIES FALSE
    "${art}/boot.art" "${work}/staged/framework/boot.art"
    "${work}/staged/framework/x86_64/boot.art")
if(NOT boot_images)
    message(FATAL_ERROR
        "The Android image has no precompiled ART boot.art. Runtime boot-image generation is disabled; "
        "stage an AOSP image containing its compatible boot image.")
endif()

# Android ASan requires guest TLS instructions outside the supported baseline.
# WinAnd stages ordinary system libraries and supports UBSan separately.
file(GLOB_RECURSE asan_libraries LIST_DIRECTORIES FALSE
    "${work}/staged/libclang_rt.asan-x86_64-android.so")
foreach(library IN LISTS asan_libraries)
    file(REMOVE "${library}")
endforeach()
execute_process(COMMAND powershell.exe -NoProfile -NonInteractive -ExecutionPolicy Bypass
    -File "${reparse_cleanup}" -Root "${work}/staged" COMMAND_ERROR_IS_FATAL ANY)
if(NOT EXISTS "${extraction_cache}/key" OR
   NOT EXISTS "${extraction_cache}/staged/framework/framework.jar" OR
   NOT EXISTS "${extraction_cache}/staged/apex/com.android.art/lib64/libart.so")
    file(REMOVE_RECURSE "${extraction_cache}")
    set(extraction_cache_temp "${CACHE_DIR}/extraction/.${extraction_key}.tmp")
    file(REMOVE_RECURSE "${extraction_cache_temp}")
    file(MAKE_DIRECTORY "${extraction_cache_temp}")
    file(COPY "${work}/staged" DESTINATION "${extraction_cache_temp}")
    file(WRITE "${extraction_cache_temp}/key" "${extraction_key}")
    file(RENAME "${extraction_cache_temp}" "${extraction_cache}")
endif()
endif()
file(MAKE_DIRECTORY "${work}/receipts")
file(WRITE "${work}/extracted.key.tmp" "${stage_key}")
file(RENAME "${work}/extracted.key.tmp" "${work}/extracted.key")
else()
    message(STATUS "Resuming AOSP staging from cached extraction")
endif()

include("${CMAKE_CURRENT_LIST_DIR}/PrepareAospLibrary.cmake")

# Apply Android's boot VDEX symlink layout after either extraction or cache
# restore. EROFS extraction omits the x86_64 aliases, and an older extraction
# cache may therefore lack them too.
restore_boot_vdex_aliases("${work}/staged")

if(NOT prepared_cache_hit AND UNPATCHED_ART_LIBRARY)
    set(staged_libart "${work}/staged/apex/com.android.art/lib64/libart.so")
    if(NOT EXISTS "${staged_libart}")
        message(FATAL_ERROR "Cannot replace libart.so: staged ART APEX library is missing")
    endif()
    file(COPY_FILE "${UNPATCHED_ART_LIBRARY}" "${staged_libart}" ONLY_IF_DIFFERENT)
    message(STATUS "Using hash-validated unpatched WinAnd libart.so")
endif()

if(PREPARE_NATIVE AND NOT prepared_cache_hit)
    if(NOT EXISTS "${NATIVE_PREP}" OR NOT EXISTS "${OBJDUMP}")
        message(FATAL_ERROR "Native AOT preparation requires winand_native_prep and LLVM objdump")
    endif()
    # These SONAMEs are supplied by libbionic-win.dll and are redirected by
    # ArtLibraries::ProvidedByBionic. Their AOSP ELF copies are never mapped,
    # so they must not block staging on guest TLS forms they contain.
    set(bionic_provided_libraries libc.so libm.so libdl.so libdl_android.so
        libstatspull.so libstatssocket.so)
    set(jobs 0)
    set(native_elf_count 0)
    set(native_plan_cache_hits 0)
    set(native_receipt_cache_hits 0)
    file(MAKE_DIRECTORY "${work}/jobs")
    set(ENV{WINAND_STAGE_WORK} "${work}")
    set(ENV{WINAND_STAGE_PREP} "${NATIVE_PREP}")
    set(ENV{WINAND_STAGE_OBJDUMP} "${OBJDUMP}")
    set(ENV{WINAND_STAGE_LAYOUT} "${FIPS_LAYOUT_DIR}")
    set(ENV{WINAND_STAGE_SYMBOLS} "${fips_symbols_viewer_url}")
    set(ENV{WINAND_STAGE_CMAKE} "${CMAKE_COMMAND}")
    set(ENV{WINAND_STAGE_WORKER} "${CMAKE_CURRENT_LIST_DIR}/PrepareAospLibrary.cmake")
    file(WRITE "${work}/prepare.ninja" [=[
rule prepare
  command = cmd.exe /D /C ""%WINAND_STAGE_CMAKE%" -DJOB=$job -P "%WINAND_STAGE_WORKER%""
  description = Preparing $library
]=])
    file(GLOB_RECURSE guest_elf_files LIST_DIRECTORIES FALSE
        "${work}/staged/*.so"
        "${work}/staged/apex/com.android.art/bin/dex2oat64"
        "${work}/staged/apex/com.android.art/bin/oatdump")
    foreach(library IN LISTS guest_elf_files)
        get_filename_component(name "${library}" NAME)
        if(name IN_LIST bionic_provided_libraries)
            continue()
        endif()
        file(RELATIVE_PATH relative_library "${work}/staged" "${library}")
        set(library_plan_policy "${native_plan_policy_identity}\n${relative_library}")
        file(READ "${library}" elf_magic LIMIT 7 HEX)
        file(READ "${library}" elf_machine OFFSET 18 LIMIT 2 HEX)
        if(elf_magic STREQUAL "7f454c46020101" AND elf_machine STREQUAL "3e00")
            math(EXPR native_elf_count "${native_elf_count} + 1")
            winand_restore_native_plan_cache("${library}" "${native_plan_cache}"
                "${library_plan_policy}" native_plan_cache_hit)
            if(native_plan_cache_hit)
                math(EXPR native_plan_cache_hits "${native_plan_cache_hits} + 1")
                continue()
            endif()
            string(SHA256 receipt_id "${library}")
            set(receipt "${work}/receipts/${receipt_id}")
            if(EXISTS "${receipt}")
                file(READ "${receipt}" saved_digests)
                winand_native_plan_receipt("${library}" "${library_plan_policy}"
                    current_digests)
                if(saved_digests STREQUAL current_digests)
                    winand_store_native_plan_cache("${library}" "${native_plan_cache}"
                        "${library_plan_policy}")
                    math(EXPR native_receipt_cache_hits
                        "${native_receipt_cache_hits} + 1")
                    continue()
                endif()
                file(REMOVE "${receipt}")
            endif()
            math(EXPR jobs "${jobs} + 1")
            file(WRITE "${work}/jobs/${jobs}" "${library}")
            file(WRITE "${work}/jobs/${jobs}.policy" "${library_plan_policy}")
            file(RELATIVE_PATH relative_library "${work}/staged" "${library}")
            string(REPLACE "$" "$$" relative_library "${relative_library}")
            file(APPEND "${work}/prepare.ninja"
                "build job${jobs}: prepare\n  job = ${jobs}\n  library = ${relative_library}\n")
        endif()
    endforeach()
    math(EXPR native_plan_rebuilds
        "${native_elf_count} - ${native_plan_cache_hits} - ${native_receipt_cache_hits}")
    message(STATUS
        "AOSP native plans: ${native_elf_count} ELF files; "
        "${native_plan_cache_hits} cache hits; "
        "${native_receipt_cache_hits} recovered receipts; "
        "${native_plan_rebuilds} to prepare")
    if(jobs GREATER 0)
        cmake_host_system_information(RESULT cores QUERY NUMBER_OF_LOGICAL_CORES)
        cmake_host_system_information(RESULT available_ram QUERY AVAILABLE_PHYSICAL_MEMORY)
        # NUMBER_OF_LOGICAL_CORES includes SMT siblings. With Hyper-Threading
        # enabled this already provides roughly two workers per physical core;
        # do not multiply the logical count a second time.
        # Reserve 2 GiB for the host and budget 3 GiB per decoder.
        math(EXPR workers "${cores}")
        math(EXPR memory_workers "(${available_ram} - 2048) / 3072")
        if(memory_workers LESS workers)
            set(workers "${memory_workers}")
        endif()
        if(workers LESS 1)
            set(workers 1)
        endif()
        message(STATUS "Preparing ${jobs} AOSP ELF files with up to ${workers} workers (${available_ram} MiB RAM available)")
        execute_process(COMMAND "${NINJA}" -f prepare.ninja -j "${workers}"
            WORKING_DIRECTORY "${work}" COMMAND_ERROR_IS_FATAL ANY)
        foreach(job RANGE 1 ${jobs})
            file(READ "${work}/jobs/${job}" prepared_library)
            string(STRIP "${prepared_library}" prepared_library)
            file(RELATIVE_PATH relative_library "${work}/staged" "${prepared_library}")
            set(prepared_library "${work}/staged/${relative_library}")
            set(library_plan_policy "${native_plan_policy_identity}\n${relative_library}")
            winand_store_native_plan_cache("${prepared_library}" "${native_plan_cache}"
                "${library_plan_policy}")
        endforeach()
    else()
        message(STATUS "All AOSP native plans are cached")
    endif()
endif()

# The stamp marks a complete generation, including preparation when enabled.
file(WRITE "${work}/staged/.winand-aosp-system-image.sha256" "${image_sha256}\n")
file(WRITE "${work}/staged/.winand-aosp-generation" "${stage_key}")
file(WRITE "${work}/staged/.winand-aosp-prebuilts" "x86-64 AOSP system image\n")
if(NOT prepared_cache_hit)
    winand_store_aosp_prepared_cache("${work}/staged" "${prepared_cache}" "${stage_key}")
endif()
set(previous "${work}/previous")
if(EXISTS "${OUTPUT}")
    file(RENAME "${OUTPUT}" "${previous}")
endif()
file(RENAME "${work}/staged" "${OUTPUT}" RESULT published)
if(NOT published STREQUAL "0")
    if(EXISTS "${previous}")
        file(RENAME "${previous}" "${OUTPUT}")
    endif()
    message(FATAL_ERROR "Could not publish staged AOSP files: ${published}")
endif()
file(REMOVE_RECURSE "${work}")
