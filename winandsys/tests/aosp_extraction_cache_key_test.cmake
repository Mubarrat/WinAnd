cmake_minimum_required(VERSION 3.24)

if(NOT DEFINED TEST_ROOT)
    message(FATAL_ERROR "TEST_ROOT is required")
endif()
file(MAKE_DIRECTORY "${TEST_ROOT}")

set(image "${TEST_ROOT}/system.img")
set(cleanup "${TEST_ROOT}/cleanup.ps1")
set(unpack_source "${TEST_ROOT}/unpack_system.cpp")
set(package_source "${TEST_ROOT}/package_file.cpp")
set(package_header "${TEST_ROOT}/package_file.h")
set(unpack_binary "${TEST_ROOT}/winand_unpack_system.exe")
set(erofs "${TEST_ROOT}/fsck.erofs.exe")
set(seven_zr "${TEST_ROOT}/7zr.exe")
set(seven_installer "${TEST_ROOT}/7z-installer.exe")
set(notices "${TEST_ROOT}/NOTICE")
set(include_notices TRUE)
foreach(input IN ITEMS "${image}" "${cleanup}" "${unpack_source}" "${package_source}"
        "${package_header}" "${unpack_binary}" "${erofs}" "${seven_zr}"
        "${seven_installer}" "${notices}")
    file(WRITE "${input}" "fixture:${input}\n")
endforeach()

include("${CMAKE_CURRENT_LIST_DIR}/../cmake/AospExtractionCacheKey.cmake")

function(compute_keys)
    file(SHA256 "${image}" image_sha256)
    set(key_arguments
        IMAGE_SHA256 "${image_sha256}"
        CLEANUP_SOURCE "${cleanup}"
        UNPACK_SOURCE "${unpack_source}"
        PACKAGE_SOURCE "${package_source}"
        PACKAGE_HEADER "${package_header}"
        UNPACK_BINARY "${unpack_binary}"
        EROFS "${erofs}"
        SEVEN_ZR "${seven_zr}"
        SEVEN_Z_INSTALLER "${seven_installer}")
    if(include_notices)
        list(APPEND key_arguments IMAGE_NOTICES "${notices}")
    endif()
    winand_compute_aosp_extraction_cache_keys(keys ${key_arguments})
    set(keys_CURRENT "${keys_CURRENT}" PARENT_SCOPE)
    set(keys_LEGACY "${keys_LEGACY}" PARENT_SCOPE)
endfunction()

compute_keys()
set(initial_current "${keys_CURRENT}")
set(initial_legacy "${keys_LEGACY}")

set(include_notices FALSE)
compute_keys()
if(keys_CURRENT STREQUAL initial_current)
    message(FATAL_ERROR "An omitted optional notices input did not affect the extraction key")
endif()
set(include_notices TRUE)
compute_keys()

file(APPEND "${unpack_binary}" "relinked\n")
compute_keys()
if(NOT keys_CURRENT STREQUAL initial_current)
    message(FATAL_ERROR "Relinking the unpacker invalidated the extracted-image cache")
endif()
if(keys_LEGACY STREQUAL initial_legacy)
    message(FATAL_ERROR "The legacy key fixture did not include the unpacker binary")
endif()

file(APPEND "${unpack_source}" "source change\n")
compute_keys()
if(keys_CURRENT STREQUAL initial_current)
    message(FATAL_ERROR "Changing unpacker source did not invalidate the extraction cache")
endif()
set(source_changed_current "${keys_CURRENT}")

file(APPEND "${image}" "new image bytes\n")
compute_keys()
if(keys_CURRENT STREQUAL source_changed_current)
    message(FATAL_ERROR "Changing the AOSP image did not invalidate the extraction cache")
endif()

file(REMOVE "${image}" "${cleanup}" "${unpack_source}" "${package_source}"
    "${package_header}" "${unpack_binary}" "${erofs}" "${seven_zr}"
    "${seven_installer}" "${notices}")
message(STATUS "AOSP extraction cache key tests passed")
