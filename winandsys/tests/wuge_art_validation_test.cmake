cmake_minimum_required(VERSION 3.24)
if(NOT DEFINED TEST_ROOT OR NOT DEFINED WUGE_PATCH_FILE)
    message(FATAL_ERROR "TEST_ROOT and WUGE_PATCH_FILE are required")
endif()
file(REMOVE_RECURSE "${TEST_ROOT}")
set(art_dir "${TEST_ROOT}/artifacts")
file(MAKE_DIRECTORY "${art_dir}")
file(WRITE "${art_dir}/libart.so" "invalid elf")
file(WRITE "${art_dir}/dex2oat" "invalid elf")
file(WRITE "${art_dir}/AOSP-ART-LICENSE" "license")
file(WRITE "${art_dir}/AOSP-ART-NOTICE" "notice")
file(SHA256 "${art_dir}/libart.so" art_hash)
file(SHA256 "${art_dir}/dex2oat" dex_hash)
file(WRITE "${art_dir}/SHA256SUMS" "${art_hash}  libart.so\n${dex_hash}  dex2oat\n")
file(SHA256 "${WUGE_PATCH_FILE}" adapter_hash)
file(WRITE "${art_dir}/BUILD-METADATA.txt"
    "format=winand-art-prebuilts-v1\n"
    "aosp_manifest_revision=ca5ae5d0d9caa5c93c6af2c1770b698ebe58b821\n"
    "art_base_commit=17abc0efe3aaf5bf18abc9de2c3c9d01f7af84d2\n"
    "art_source_state=wuge-runtime-adapter\n"
    "art_wuge_runtime_patch_sha256=${adapter_hash}\n"
    "target_product=module_x86_64\n")
execute_process(COMMAND "${CMAKE_COMMAND}" "-DART_DIR=${art_dir}"
    "-DWUGE_PATCH_FILE=${WUGE_PATCH_FILE}"
    -P "${CMAKE_CURRENT_LIST_DIR}/../cmake/ValidateWugeArt.cmake"
    RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
if(result EQUAL 0 OR NOT "${output}${error}" MATCHES "must be a little-endian x86-64 ELF")
    message(FATAL_ERROR "WUGE ART validator accepted invalid ELF or reported the wrong error")
endif()
file(APPEND "${art_dir}/BUILD-METADATA.txt" "art_patch_sha256=unexpected\n")
execute_process(COMMAND "${CMAKE_COMMAND}" "-DART_DIR=${art_dir}"
    "-DWUGE_PATCH_FILE=${WUGE_PATCH_FILE}"
    -P "${CMAKE_CURRENT_LIST_DIR}/../cmake/ValidateWugeArt.cmake"
    RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
if(result EQUAL 0 OR NOT "${output}${error}" MATCHES "must not claim legacy patched-source provenance")
    message(FATAL_ERROR "WUGE ART validator accepted legacy patched-source provenance")
endif()
message(STATUS "WUGE ART provenance validation test passed")
