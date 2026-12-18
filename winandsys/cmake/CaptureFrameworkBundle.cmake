cmake_minimum_required(VERSION 3.24)

foreach(required IN ITEMS WORKER SYSTEM_ROOT OUTPUT)
    if(NOT DEFINED ${required} OR "${${required}}" STREQUAL "")
        message(FATAL_ERROR "${required} is required to capture the staged framework bundle")
    endif()
endforeach()

if(NOT EXISTS "${WORKER}" OR NOT IS_DIRECTORY "${SYSTEM_ROOT}")
    message(FATAL_ERROR "The framework capture worker or staged AOSP system tree is missing")
endif()
foreach(marker IN ITEMS
        "${SYSTEM_ROOT}/.winand-aosp-system-image.sha256"
        "${SYSTEM_ROOT}/.winand-aosp-generation")
    if(NOT EXISTS "${marker}")
        message(FATAL_ERROR "AOSP staging marker is missing: ${marker}")
    endif()
endforeach()

get_filename_component(output_directory "${OUTPUT}" DIRECTORY)
file(MAKE_DIRECTORY "${output_directory}")
set(temporary "${OUTPUT}.capture-tmp")
set(previous "${OUTPUT}.previous")
file(REMOVE "${temporary}")

execute_process(
    COMMAND "${WORKER}" --capture-bundle "${SYSTEM_ROOT}" "${temporary}"
    RESULT_VARIABLE capture_result
)
if(NOT "${capture_result}" STREQUAL "0")
    file(REMOVE "${temporary}")
    message(FATAL_ERROR "Framework bundle capture failed (exit ${capture_result})")
endif()
if(NOT EXISTS "${temporary}")
    message(FATAL_ERROR "Framework capture worker did not produce an output bundle")
endif()

file(SIZE "${temporary}" bundle_size)
if(bundle_size LESS 128)
    file(REMOVE "${temporary}")
    message(FATAL_ERROR "Captured framework bundle is truncated (${bundle_size} bytes)")
endif()
file(READ "${temporary}" bundle_header LIMIT 8 HEX)
if(NOT bundle_header STREQUAL "5746423105000000")
    file(REMOVE "${temporary}")
    message(FATAL_ERROR "Captured framework bundle is not a supported WFB1 v5 artifact")
endif()

# Replace an existing build cache entry only after a complete capture passes
# format validation. Keep the old copy available if publication fails.
if(EXISTS "${OUTPUT}")
    file(REMOVE "${previous}")
    file(RENAME "${OUTPUT}" "${previous}" RESULT rename_result)
    if(NOT rename_result STREQUAL "0")
        file(REMOVE "${temporary}")
        message(FATAL_ERROR "Cannot preserve the previous framework cache: ${rename_result}")
    endif()
endif()
file(RENAME "${temporary}" "${OUTPUT}" RESULT rename_result)
if(NOT rename_result STREQUAL "0")
    if(EXISTS "${previous}")
        file(RENAME "${previous}" "${OUTPUT}")
    endif()
    file(REMOVE "${temporary}")
    message(FATAL_ERROR "Cannot publish captured framework bundle: ${rename_result}")
endif()
file(REMOVE "${previous}")
message(STATUS "Cached generated framework bundle (${bundle_size} bytes): ${OUTPUT}")
