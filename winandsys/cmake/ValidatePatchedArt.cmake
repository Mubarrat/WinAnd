cmake_minimum_required(VERSION 3.24)

if(NOT DEFINED ART_DIR OR NOT IS_DIRECTORY "${ART_DIR}")
    message(FATAL_ERROR "ART_DIR must name a directory containing WinAnd ART artifacts")
endif()
if(NOT DEFINED PATCH_FILE OR NOT EXISTS "${PATCH_FILE}")
    message(FATAL_ERROR "PATCH_FILE must name the repository art-winand.patch")
endif()

foreach(required IN ITEMS libart.so dex2oat BUILD-METADATA.txt SHA256SUMS
                          AOSP-ART-LICENSE AOSP-ART-NOTICE)
    if(NOT EXISTS "${ART_DIR}/${required}" OR IS_DIRECTORY "${ART_DIR}/${required}")
        message(FATAL_ERROR "Patched ART artifact is missing ${required}")
    endif()
endforeach()

file(STRINGS "${ART_DIR}/BUILD-METADATA.txt" metadata)
file(SHA256 "${PATCH_FILE}" expected_patch_hash)
set(expected_metadata
    "format=winand-art-prebuilts-v1"
    "aosp_manifest_revision=4d72de2fe043005a7b716283d562c4211bd9f02c"
    "art_base_commit=b753cf97923c3695338d21466fa14c57b480a59a"
    "art_patch_sha256=${expected_patch_hash}"
    "target_product=aosp_x86_64-trunk_staging")
foreach(line IN LISTS expected_metadata)
    if(NOT line IN_LIST metadata)
        message(FATAL_ERROR "Patched ART metadata does not contain the expected '${line}'")
    endif()
endforeach()

file(STRINGS "${ART_DIR}/SHA256SUMS" checksums)
foreach(name IN ITEMS libart.so dex2oat)
    file(SHA256 "${ART_DIR}/${name}" expected_hash)
    set(found_hash FALSE)
    foreach(line IN LISTS checksums)
        if(line STREQUAL "${expected_hash}  ${name}")
            set(found_hash TRUE)
            break()
        endif()
    endforeach()
    if(NOT found_hash)
        message(FATAL_ERROR "${name} does not match the recorded SHA-256")
    endif()
    file(READ "${ART_DIR}/${name}" elf_identity LIMIT 6 HEX)
    file(READ "${ART_DIR}/${name}" elf_machine OFFSET 18 LIMIT 2 HEX)
    if(NOT elf_identity STREQUAL "7f454c460201" OR NOT elf_machine STREQUAL "3e00")
        message(FATAL_ERROR "${name} must be a little-endian x86-64 ELF binary")
    endif()
endforeach()

message(STATUS "Validated pinned WinAnd ART prebuilts in ${ART_DIR}")
