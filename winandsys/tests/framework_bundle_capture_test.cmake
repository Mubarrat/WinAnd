cmake_minimum_required(VERSION 3.24)

foreach(required IN ITEMS CMAKE_COMMAND WORKER CAPTURE_SCRIPT TEST_ROOT)
    if(NOT DEFINED ${required} OR "${${required}}" STREQUAL "")
        message(FATAL_ERROR "${required} is required for framework cache tests")
    endif()
endforeach()

file(REMOVE_RECURSE "${TEST_ROOT}")
set(system_root "${TEST_ROOT}/system")
set(bundle "${TEST_ROOT}/bin/android/framework-bundle.bin")
set(runtime_bin "${TEST_ROOT}/bin")
set(android_bin "${runtime_bin}/android")
file(MAKE_DIRECTORY "${system_root}" "${android_bin}")
file(COPY_FILE "${WORKER}" "${runtime_bin}/winand_aot_worker.exe")
file(WRITE "${android_bin}/libwinand-unwind.so" "unwinder")
file(WRITE "${android_bin}/libwinand-unwind.so.winand-tls.bin" "unwinder-plan")
set(runtime_worker "${runtime_bin}/winand_aot_worker.exe")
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
unset(ENV{WINAND_FAKE_BUNDLE_INVALID})

set(capture_args
    "-DWORKER=${runtime_worker}"
    "-DBRIDGE=${runtime_worker}"
    "-DBIONIC=${runtime_worker}"
    "-DFRAMEWORK=${runtime_worker}"
    "-DUNWINDER=${android_bin}/libwinand-unwind.so"
    "-DUNWINDER_PLAN=${android_bin}/libwinand-unwind.so.winand-tls.bin"
    "-DSYSTEM_ROOT=${system_root}"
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
string(FIND "${initial_manifest}" "worker=../winand_aot_worker.exe:" worker_path_index)
string(FIND "${initial_manifest}" "unwinder=./libwinand-unwind.so:" unwinder_path_index)
string(FIND "${initial_manifest}" "unwinder_plan=./libwinand-unwind.so.winand-tls.bin:" unwinder_plan_path_index)
string(FIND "${initial_manifest}" "capture_script=" capture_script_index)
string(FIND "${initial_manifest}" "source/" source_path_index)
string(FIND "${initial_manifest}" "build/" build_path_index)
if(NOT initial_manifest MATCHES "image_sha256=${image_hash}" OR
   NOT initial_manifest MATCHES "preparation_generation=${generation}" OR
   worker_path_index EQUAL -1 OR unwinder_path_index EQUAL -1 OR
   unwinder_plan_path_index EQUAL -1 OR capture_script_index GREATER_EQUAL 0 OR
   source_path_index GREATER_EQUAL 0 OR build_path_index GREATER_EQUAL 0 OR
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

unset(ENV{WINAND_FAKE_BUNDLE_FAIL})
set(ENV{WINAND_FAKE_BUNDLE_VERSION} "10")
execute_process(COMMAND "${CMAKE_COMMAND}" ${capture_args}
    RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
if("${result}" STREQUAL "0" OR NOT error MATCHES "not a supported WFB1 v11 artifact")
    message(FATAL_ERROR "An obsolete framework bundle was accepted: ${output}${error}")
endif()
file(SHA256 "${bundle}" after_obsolete_hash)
file(READ "${bundle}.manifest" after_obsolete_manifest)
if(NOT after_obsolete_hash STREQUAL initial_bundle_hash OR
   NOT after_obsolete_manifest STREQUAL initial_manifest)
    message(FATAL_ERROR "Obsolete capture replaced the published bundle or its identity")
endif()

unset(ENV{WINAND_FAKE_BUNDLE_VERSION})
set(ENV{WINAND_FAKE_BUNDLE_INVALID} "1")
execute_process(COMMAND "${CMAKE_COMMAND}" ${capture_args}
    RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
if("${result}" STREQUAL "0" OR NOT error MATCHES "failed restore validation")
    message(FATAL_ERROR "An invalid v11 framework bundle was accepted: ${output}${error}")
endif()
file(SHA256 "${bundle}" after_invalid_hash)
file(READ "${bundle}.manifest" after_invalid_manifest)
if(NOT after_invalid_hash STREQUAL initial_bundle_hash OR
   NOT after_invalid_manifest STREQUAL initial_manifest)
    message(FATAL_ERROR "Invalid v11 capture replaced the published bundle or its identity")
endif()

message(STATUS "Framework capture cache identity and fail-closed behavior passed")
