cmake_minimum_required(VERSION 3.24)

if(NOT DEFINED TEST_ROOT)
    message(FATAL_ERROR "TEST_ROOT is required")
endif()
get_filename_component(TEST_ROOT "${TEST_ROOT}" ABSOLUTE)
file(REMOVE_RECURSE "${TEST_ROOT}")
set(staged "${TEST_ROOT}/source/staged")
set(cache "${TEST_ROOT}/cache/prepared/test-key")
file(MAKE_DIRECTORY
    "${staged}/framework"
    "${staged}/apex/com.android.art/lib64"
    "${staged}/lib64")
file(WRITE "${staged}/framework/framework.jar" "framework\n")
file(WRITE "${staged}/apex/com.android.art/lib64/libart.so" "art\n")
file(WRITE "${staged}/.winand-aosp-generation" "test-key")
file(WRITE "${staged}/.winand-aosp-prebuilts" "fixture\n")
file(WRITE "${staged}/lib64/libexample.so" "library\n")
file(WRITE "${staged}/lib64/libexample.so.winand-tls.bin" "plan\n")

include("${CMAKE_CURRENT_LIST_DIR}/../cmake/AospPreparedCache.cmake")
winand_store_aosp_prepared_cache("${TEST_ROOT}/source/staged" "${cache}" "test-key")
winand_validate_aosp_prepared_cache("${cache}" "test-key" cache_valid)
if(NOT cache_valid)
    message(FATAL_ERROR "A newly published prepared cache was rejected")
endif()

# The staging destination is named "system", while the cache payload directory
# must always be named "staged" regardless of the source directory name.
set(published_system "${TEST_ROOT}/published/system")
file(MAKE_DIRECTORY "${TEST_ROOT}/published")
file(COPY "${staged}/" DESTINATION "${published_system}")
set(seed_cache "${TEST_ROOT}/cache/seeded/test-key")
winand_store_aosp_prepared_cache("${published_system}" "${seed_cache}" "test-key")
winand_validate_aosp_prepared_cache("${seed_cache}" "test-key" cache_valid)
if(NOT cache_valid)
    message(FATAL_ERROR "A cache seeded from the published system tree was rejected")
endif()

file(APPEND "${cache}/staged/lib64/libexample.so.winand-tls.bin" "corruption\n")
winand_validate_aosp_prepared_cache("${cache}" "test-key" cache_valid)
if(cache_valid)
    message(FATAL_ERROR "A modified prepared artifact passed cache validation")
endif()

winand_store_aosp_prepared_cache("${TEST_ROOT}/source/staged" "${cache}" "test-key")
file(WRITE "${cache}/staged/untracked.bin" "unmanifested\n")
winand_validate_aosp_prepared_cache("${cache}" "test-key" cache_valid)
if(cache_valid)
    message(FATAL_ERROR "An unmanifested prepared-cache file was accepted")
endif()

winand_validate_aosp_prepared_cache("${cache}" "another-key" cache_valid)
if(cache_valid)
    message(FATAL_ERROR "A cache from a different preparation key was accepted")
endif()
message(STATUS "AOSP prepared cache tests passed")
