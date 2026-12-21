cmake_minimum_required(VERSION 3.24)

foreach(required IN ITEMS CMAKE_COMMAND WORKER CAPTURE_SCRIPT TEST_ROOT SOURCE_ROOT BINARY_ROOT)
    if(NOT DEFINED ${required} OR "${${required}}" STREQUAL "")
        message(FATAL_ERROR "${required} is required for framework cache tests")
    endif()
endforeach()

file(REMOVE_RECURSE "${TEST_ROOT}")
set(system_root "${TEST_ROOT}/system")
set(bundle "${TEST_ROOT}/bin/android/framework-bundle.bin")
file(MAKE_DIRECTORY "${system_root}" "${TEST_ROOT}/bin/android")
string(REPEAT "a" 64 image_hash)
string(REPEAT "b" 64 generation)
file(WRITE "${system_root}/.winand-aosp-system-image.sha256" "${image_hash}\n")
file(WRITE "${system_root}/.winand-aosp-generation" "${generation}")
file(WRITE "${system_root}/build.prop"
    "ro.build.fingerprint=winand/test:17/test/build:userdebug/test-keys\n")
set(calls "${TEST_ROOT}/worker-calls.txt")
set(ENV{WINAND_FAKE_BUNDLE_CALLS} "${calls}")
unset(ENV{WINAND_FAKE_BUNDLE_FAIL})
unset(ENV{WINAND_FAKE_BUNDLE_VERSION})

set(capture_args
    "-DWORKER=${WORKER}"
    "-DBRIDGE=${WORKER}"
    "-DBIONIC=${WORKER}"
    "-DFRAMEWORK=${WORKER}"
    "-DUNWINDER=${WORKER}"
    "-DUNWINDER_PLAN=${WORKER}"
    "-DSYSTEM_ROOT=${system_root}"
    "-DSOURCE_ROOT=${SOURCE_ROOT}"
    "-DBINARY_ROOT=${BINARY_ROOT}"
    "-DOUTPUT=${bundle}"
    "-P" "${CAPTURE_SCRIPT}")

execute_process(COMMAND "${CMAKE_COMMAND}" ${capture_args}
    RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
if(NOT "${result}" STREQUAL "0")
    message(FATAL_ERROR "Initial framework capture failed: ${output}${error}")
endif()
if(NOT EXISTS "${bundle}" OR NOT EXISTS "${bundle}.manifest")
    message(FATAL_ERROR "Framework bundle and its cache identity were not published")
endif()
file(SHA256 "${bundle}" initial_bundle_hash)
file(SIZE "${bundle}" initial_size)
file(READ "${bundle}.manifest" initial_manifest)
if(NOT initial_manifest MATCHES "image_sha256=${image_hash}" OR
   NOT initial_manifest MATCHES "preparation_generation=${generation}" OR
   NOT initial_manifest MATCHES "worker=build/" OR
   NOT initial_manifest MATCHES "capture_script=source/winandsys/cmake/CaptureFrameworkBundle.cmake:" OR
   NOT initial_manifest MATCHES "bundle_size=${initial_size}" OR
   NOT initial_manifest MATCHES "bundle_sha256=${initial_bundle_hash}" OR
   initial_manifest MATCHES "[A-Za-z]:/")
    message(FATAL_ERROR "Framework cache identity does not record its input generation and output digest")
endif()

# A matching cache is a real hit even when the capture executable would fail.
set(ENV{WINAND_FAKE_BUNDLE_FAIL} "1")
execute_process(COMMAND "${CMAKE_COMMAND}" ${capture_args}
    RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
if(NOT "${result}" STREQUAL "0")
    message(FATAL_ERROR "A valid framework cache was not reused: ${output}${error}")
endif()
file(READ "${calls}" call_log)
if(NOT call_log STREQUAL "x")
    message(FATAL_ERROR "Framework cache hit unnecessarily invoked the capture worker")
endif()

# A changed preparation generation must not be satisfied by the previous
# bundle when a fresh capture fails. The stale cache remains marked stale.
string(REPEAT "c" 64 generation)
file(WRITE "${system_root}/.winand-aosp-generation" "${generation}")
execute_process(COMMAND "${CMAKE_COMMAND}" ${capture_args}
    RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
if("${result}" STREQUAL "0")
    message(FATAL_ERROR "A stale framework cache was accepted after capture failure")
endif()
file(SHA256 "${bundle}" after_failure_hash)
file(READ "${bundle}.manifest" after_failure_manifest)
if(NOT after_failure_hash STREQUAL initial_bundle_hash OR
   after_failure_manifest MATCHES "preparation_generation=${generation}")
    message(FATAL_ERROR "Failed capture published stale or partially updated cache state")
endif()
file(READ "${calls}" call_log)
if(NOT call_log STREQUAL "xx")
    message(FATAL_ERROR "Stale cache validation did not attempt exactly one fresh capture")
endif()

message(STATUS "Framework capture cache identity and fail-closed behavior passed")
