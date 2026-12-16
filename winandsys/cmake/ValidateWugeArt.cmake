cmake_minimum_required(VERSION 3.24)

if(NOT DEFINED ART_DIR OR NOT IS_DIRECTORY "${ART_DIR}")
    message(FATAL_ERROR "ART_DIR must name a directory containing WinAnd ART artifacts")
endif()
if(NOT DEFINED WUGE_PATCH_FILE OR NOT EXISTS "${WUGE_PATCH_FILE}")
    message(FATAL_ERROR "WUGE_PATCH_FILE must name the WUGE ART runtime adapter")
endif()

foreach(required IN ITEMS libart.so dex2oat BUILD-METADATA.txt SHA256SUMS
                          AOSP-ART-LICENSE AOSP-ART-NOTICE)
    if(NOT EXISTS "${ART_DIR}/${required}" OR IS_DIRECTORY "${ART_DIR}/${required}")
        message(FATAL_ERROR "WUGE ART artifact is missing ${required}")
    endif()
endforeach()

file(SHA256 "${WUGE_PATCH_FILE}" expected_adapter_hash)
file(STRINGS "${ART_DIR}/BUILD-METADATA.txt" metadata)
set(expected_metadata
    "format=winand-art-prebuilts-v1"
    "aosp_manifest_revision=ca5ae5d0d9caa5c93c6af2c1770b698ebe58b821"
    "art_base_commit=17abc0efe3aaf5bf18abc9de2c3c9d01f7af84d2"
    "art_source_state=wuge-runtime-adapter"
    "art_wuge_runtime_patch_sha256=${expected_adapter_hash}"
    "target_product=module_x86_64")
foreach(line IN LISTS expected_metadata)
    if(NOT line IN_LIST metadata)
        message(FATAL_ERROR "WUGE ART metadata does not contain the expected '${line}'")
    endif()
endforeach()
foreach(line IN LISTS metadata)
    if(line MATCHES "^art_patch_sha256=" OR
       (line MATCHES "^art_source_state=" AND
        NOT line STREQUAL "art_source_state=wuge-runtime-adapter"))
        message(FATAL_ERROR "WUGE ART metadata must not claim legacy patched-source provenance")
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
message(STATUS "Validated pinned WinAnd ART runtime-adapter prebuilts in ${ART_DIR}")
