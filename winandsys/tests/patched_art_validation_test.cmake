cmake_minimum_required(VERSION 3.24)

if(NOT DEFINED TEST_ROOT OR NOT DEFINED PATCH_FILE OR NOT DEFINED VALIDATOR)
    message(FATAL_ERROR "TEST_ROOT, PATCH_FILE, and VALIDATOR are required")
endif()
file(REMOVE_RECURSE "${TEST_ROOT}")
file(MAKE_DIRECTORY "${TEST_ROOT}/artifacts")
set(artifact_dir "${TEST_ROOT}/artifacts")
file(WRITE "${artifact_dir}/libart.so" "not an ELF image")
file(WRITE "${artifact_dir}/dex2oat" "not an ELF image")
file(WRITE "${artifact_dir}/AOSP-ART-LICENSE" "license")
file(WRITE "${artifact_dir}/AOSP-ART-NOTICE" "notice")
file(SHA256 "${PATCH_FILE}" patch_hash)
file(WRITE "${artifact_dir}/BUILD-METADATA.txt"
    "format=winand-art-prebuilts-v1\n"
    "aosp_manifest_revision=ad156f32caaa06dae91c02d443f6a8fe210eaa54\n"
    "art_base_commit=b753cf97923c3695338d21466fa14c57b480a59a\n"
    "art_patch_sha256=${patch_hash}\n"
    "target_product=aosp_x86_64-trunk_staging\n")
file(SHA256 "${artifact_dir}/libart.so" libart_hash)
file(SHA256 "${artifact_dir}/dex2oat" dex2oat_hash)
file(WRITE "${artifact_dir}/SHA256SUMS"
    "${libart_hash}  libart.so\n${dex2oat_hash}  dex2oat\n")

execute_process(COMMAND "${CMAKE_COMMAND}"
    "-DART_DIR=${artifact_dir}"
    "-DPATCH_FILE=${PATCH_FILE}"
    -P "${VALIDATOR}"
    RESULT_VARIABLE result
    OUTPUT_VARIABLE output
    ERROR_VARIABLE error)
if(result EQUAL 0)
    message(FATAL_ERROR "Patched ART validator accepted non-ELF artifacts")
endif()
if(NOT "${output}${error}" MATCHES "must be a little-endian x86-64 ELF binary")
    message(FATAL_ERROR "Malformed ART artifacts failed for an unexpected reason: ${output}${error}")
endif()

file(REMOVE_RECURSE "${TEST_ROOT}")
message(STATUS "Patched ART validation rejects malformed binaries")
