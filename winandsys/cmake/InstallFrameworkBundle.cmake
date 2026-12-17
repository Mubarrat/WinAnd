cmake_minimum_required(VERSION 3.24)

foreach(required IN ITEMS ARCHIVE MANIFEST NOTICE_FILE SYSTEM_ROOT SEVEN_ZR OUTPUT)
    if(NOT DEFINED ${required} OR "${${required}}" STREQUAL "")
        message(FATAL_ERROR "${required} is required to install the distributed framework bundle")
    endif()
endforeach()
include("${MANIFEST}")
if(NOT WINAND_FRAMEWORK_BUNDLE_FORMAT_VERSION EQUAL 5)
    message(FATAL_ERROR
        "The distributed framework bundle is format ${WINAND_FRAMEWORK_BUNDLE_FORMAT_VERSION}; "
        "this runtime requires WFB1 format 5. Recapture and redistribute the bundle.")
endif()
if(NOT "${OUTPUT}" STREQUAL "${SYSTEM_ROOT}/framework-bundle.bin")
    message(FATAL_ERROR "Framework bundle output must stay inside the staged Android system tree")
endif()

set(image_marker "${SYSTEM_ROOT}/.winand-aosp-system-image.sha256")
if(NOT EXISTS "${image_marker}")
    message(FATAL_ERROR "Staged AOSP image provenance is missing: ${image_marker}")
endif()
file(READ "${image_marker}" staged_image_sha256)
string(STRIP "${staged_image_sha256}" staged_image_sha256)
if(NOT "${staged_image_sha256}" STREQUAL "${WINAND_FRAMEWORK_AOSP_IMAGE_SHA256}")
    message(FATAL_ERROR
        "The distributed framework bundle targets Android image ${WINAND_FRAMEWORK_AOSP_BUILD_ID} "
        "(${WINAND_FRAMEWORK_AOSP_IMAGE_SHA256}), but the staged image is ${staged_image_sha256}. "
        "Select the matching pinned system image and bundle.")
endif()

set(generation_marker "${SYSTEM_ROOT}/.winand-aosp-generation")
if(NOT EXISTS "${generation_marker}")
    message(FATAL_ERROR "Staged AOSP preparation provenance is missing: ${generation_marker}")
endif()
file(READ "${generation_marker}" staged_generation_key)
string(STRIP "${staged_generation_key}" staged_generation_key)
if(NOT "${staged_generation_key}" STREQUAL "${WINAND_FRAMEWORK_AOSP_GENERATION_KEY}")
    message(FATAL_ERROR
        "The distributed framework bundle was prepared with generation "
        "${WINAND_FRAMEWORK_AOSP_GENERATION_KEY}, but the staged AOSP libraries use "
        "${staged_generation_key}. Update the distributed bundle and manifest together.")
endif()

set(notice_file "${SYSTEM_ROOT}/etc/NOTICE.xml.gz")
if(NOT EXISTS "${notice_file}")
    message(FATAL_ERROR "Pinned Android license notices are missing: ${notice_file}")
endif()
file(SHA256 "${NOTICE_FILE}" distributed_notice_sha256)
file(SHA256 "${notice_file}" staged_notice_sha256)
if(NOT "${distributed_notice_sha256}" STREQUAL "${WINAND_FRAMEWORK_AOSP_NOTICE_SHA256}" OR
   NOT "${staged_notice_sha256}" STREQUAL "${WINAND_FRAMEWORK_AOSP_NOTICE_SHA256}")
    message(FATAL_ERROR "Pinned Android notice file does not match the distributed framework bundle")
endif()

file(SHA256 "${ARCHIVE}" archive_sha256)
if(NOT "${archive_sha256}" STREQUAL "${WINAND_FRAMEWORK_BUNDLE_ARCHIVE_SHA256}")
    message(FATAL_ERROR "Distributed framework bundle archive SHA-256 mismatch")
endif()

get_filename_component(output_dir "${OUTPUT}" DIRECTORY)
file(MAKE_DIRECTORY "${output_dir}")
set(temporary_dir "${OUTPUT}.extract")
file(REMOVE_RECURSE "${temporary_dir}")
file(MAKE_DIRECTORY "${temporary_dir}")
execute_process(
    COMMAND "${SEVEN_ZR}" e -y "-o${temporary_dir}" "${ARCHIVE}" framework-bundle.bin
    RESULT_VARIABLE extract_result
    OUTPUT_VARIABLE extract_stdout
    ERROR_VARIABLE extract_stderr)
if(NOT extract_result EQUAL 0)
    file(REMOVE_RECURSE "${temporary_dir}")
    message(FATAL_ERROR
        "Could not extract distributed framework bundle (${extract_result}): "
        "${extract_stdout}${extract_stderr}")
endif()
set(extracted "${temporary_dir}/framework-bundle.bin")
if(NOT EXISTS "${extracted}")
    file(REMOVE_RECURSE "${temporary_dir}")
    message(FATAL_ERROR "Distributed archive did not contain framework-bundle.bin")
endif()
file(READ "${extracted}" bundle_header HEX LIMIT 8)
if(NOT "${bundle_header}" STREQUAL "5746423105000000")
    file(REMOVE_RECURSE "${temporary_dir}")
    message(FATAL_ERROR "Distributed framework bundle header does not identify WFB1 format 5")
endif()
file(SIZE "${extracted}" extracted_size)
file(SHA256 "${extracted}" extracted_sha256)
if(NOT extracted_size EQUAL WINAND_FRAMEWORK_BUNDLE_SIZE OR
   NOT "${extracted_sha256}" STREQUAL "${WINAND_FRAMEWORK_BUNDLE_SHA256}")
    file(REMOVE_RECURSE "${temporary_dir}")
    message(FATAL_ERROR "Extracted framework bundle failed size or SHA-256 validation")
endif()
file(RENAME "${extracted}" "${OUTPUT}")
file(REMOVE_RECURSE "${temporary_dir}")
