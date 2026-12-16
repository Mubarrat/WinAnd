cmake_minimum_required(VERSION 3.24)
if(NOT DEFINED TEST_ROOT)
    message(FATAL_ERROR "TEST_ROOT is required")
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
file(WRITE "${art_dir}/BUILD-METADATA.txt"
    "format=winand-art-prebuilts-v1\n"
    "aosp_manifest_revision=ca5ae5d0d9caa5c93c6af2c1770b698ebe58b821\n"
    "art_base_commit=17abc0efe3aaf5bf18abc9de2c3c9d01f7af84d2\n"
    "art_source_state=patched\n"
    "target_product=module_x86_64\n")
execute_process(COMMAND "${CMAKE_COMMAND}" "-DART_DIR=${art_dir}"
    -P "${CMAKE_CURRENT_LIST_DIR}/../cmake/ValidateUnpatchedArt.cmake"
    RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
if(result EQUAL 0 OR NOT "${output}${error}" MATCHES "art_source_state=unpatched")
    message(FATAL_ERROR "Unpatched ART validator accepted or misreported patched metadata")
endif()
file(APPEND "${art_dir}/BUILD-METADATA.txt" "art_source_state=unpatched\n")
file(APPEND "${art_dir}/BUILD-METADATA.txt" "art_patch_sha256=unexpected\n")
file(APPEND "${art_dir}/BUILD-METADATA.txt" "art_wuge_runtime_patch_sha256=unexpected\n")
execute_process(COMMAND "${CMAKE_COMMAND}" "-DART_DIR=${art_dir}"
    -P "${CMAKE_CURRENT_LIST_DIR}/../cmake/ValidateUnpatchedArt.cmake"
    RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
if(result EQUAL 0 OR NOT "${output}${error}" MATCHES "must not claim patched source provenance")
    message(FATAL_ERROR "Unpatched ART validator accepted patch-specific provenance")
endif()
message(STATUS "Unpatched ART provenance validation test passed")
