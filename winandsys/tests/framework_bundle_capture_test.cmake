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
set(runtime_android "${runtime_bin}/android")
file(MAKE_DIRECTORY "${system_root}" "${runtime_android}")
file(COPY_FILE "${WORKER}" "${runtime_bin}/winand_aot_worker.exe")
file(COPY_FILE "${WORKER}" "${runtime_bin}/winand_art_bridge.dll")
file(COPY_FILE "${WORKER}" "${runtime_bin}/libbionic-win.dll")
file(COPY_FILE "${WORKER}" "${runtime_bin}/winand_framework.dll")
file(COPY_FILE "${WORKER}" "${runtime_android}/libwinand-unwind.so")
file(COPY_FILE "${WORKER}" "${runtime_android}/libwinand-unwind.so.winand-tls.bin")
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
    "-DWORKER=${runtime_bin}/winand_aot_worker.exe"
    "-DBRIDGE=${runtime_bin}/winand_art_bridge.dll"
    "-DBIONIC=${runtime_bin}/libbionic-win.dll"
    "-DFRAMEWORK=${runtime_bin}/winand_framework.dll"
    "-DUNWINDER=${runtime_android}/libwinand-unwind.so"
    "-DUNWINDER_PLAN=${runtime_android}/libwinand-unwind.so.winand-tls.bin"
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
if(NOT initial_manifest MATCHES "image_sha256=${image_hash}" OR
   NOT initial_manifest MATCHES "preparation_generation=${generation}" OR
   NOT initial_manifest MATCHES "worker=\.\./winand_aot_worker\.exe:" OR
   NOT initial_manifest MATCHES "bridge=\.\./winand_art_bridge\.dll:" OR
   NOT initial_manifest MATCHES "bionic=\.\./libbionic-win\.dll:" OR
   NOT initial_manifest MATCHES "framework=\.\./winand_framework\.dll:" OR
   NOT initial_manifest MATCHES "unwinder=\./libwinand-unwind\.so:" OR
   NOT initial_manifest MATCHES "unwinder_plan=\./libwinand-unwind\.so\.winand-tls\.bin:" OR
   NOT initial_manifest MATCHES "bundle_size=${initial_size}" OR
   NOT initial_manifest MATCHES "bundle_sha256=${initial_bundle_hash}" OR
   initial_manifest MATCHES "[A-Za-z]:[/\\]" OR
   initial_manifest MATCHES "capture_script=" OR
   initial_manifest MATCHES "source/|build/|CaptureFrameworkBundle\.cmake")
    message(FATAL_ERROR "Framework manifest is not a relocatable WinAndSys runtime manifest: ${initial_manifest}")
endif()

# Every manifest path must resolve from the bundle directory and remain valid
# after the complete bin tree is relocated to another machine/location.
set(manifest_directory "${bundle}.manifest")
get_filename_component(manifest_directory "${manifest_directory}" DIRECTORY)
foreach(runtime_name IN ITEMS worker bridge bionic framework unwinder unwinder_plan)
    string(REGEX MATCH "(^|\n)${runtime_name}=([^:]+):[0-9a-f]+" runtime_match "${initial_manifest}")
    if(NOT runtime_match)
        message(FATAL_ERROR "Framework manifest is missing ${runtime_name}")
    endif()
    set(runtime_relative_path "${CMAKE_MATCH_2}")
    if(NOT EXISTS "${manifest_directory}/${runtime_relative_path}")
        message(FATAL_ERROR "Framework manifest path does not resolve: ${runtime_relative_path}")
    endif()
endforeach()
set(relocated_bin "${TEST_ROOT}/relocated/bin")
file(COPY "${runtime_bin}" DESTINATION "${TEST_ROOT}/relocated")
foreach(runtime_name IN ITEMS worker bridge bionic framework unwinder unwinder_plan)
    string(REGEX MATCH "(^|\n)${runtime_name}=([^:]+):[0-9a-f]+" runtime_match "${initial_manifest}")
    set(runtime_relative_path "${CMAKE_MATCH_2}")
    if(NOT EXISTS "${relocated_bin}/android/${runtime_relative_path}")
        message(FATAL_ERROR "Relocated framework manifest path does not resolve: ${runtime_relative_path}")
    endif()
endforeach()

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
