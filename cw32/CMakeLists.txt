cmake_minimum_required(VERSION 3.25)
project(cw32 VERSION 0.2.0 LANGUAGES CXX)

add_library(cw32 INTERFACE)
add_library(cw32::cw32 ALIAS cw32)
target_compile_features(cw32 INTERFACE cxx_std_23)
target_include_directories(cw32 INTERFACE
	$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
	$<INSTALL_INTERFACE:include>)

option(CW32_BUILD_TESTS "Build compile-time interface tests" ON)
if(CW32_BUILD_TESTS)
	enable_testing()
	add_executable(cw32_compile_tests tests/compile.cpp)
	target_link_libraries(cw32_compile_tests PRIVATE cw32::cw32)
	add_test(NAME cw32_compile_tests COMMAND cw32_compile_tests)

	add_executable(cw32_private_object_tests tests/private-object.cpp)
	target_link_libraries(cw32_private_object_tests PRIVATE cw32::cw32)
	add_test(NAME cw32_private_object_tests COMMAND cw32_private_object_tests)
endif()

include(GNUInstallDirs)
install(TARGETS cw32 EXPORT cw32Targets)
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(EXPORT cw32Targets NAMESPACE cw32:: DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/cw32)

add_custom_target(cw32_check_public_headers
	COMMAND ${CMAKE_COMMAND} -DCW32_ROOT=${CMAKE_CURRENT_SOURCE_DIR}
		-P ${CMAKE_CURRENT_SOURCE_DIR}/tools/check-public-headers.cmake
	VERBATIM)

set(CW32_SDK_INCLUDE_DIR "" CACHE PATH "Selected Windows SDK Include/<version> directory")
if(CW32_SDK_INCLUDE_DIR)
	add_custom_target(cw32_sdk_header_inventory
		COMMAND ${CMAKE_COMMAND} -DCW32_SDK_INCLUDE_DIR=${CW32_SDK_INCLUDE_DIR}
			-P ${CMAKE_CURRENT_SOURCE_DIR}/tools/scan-sdk-headers.cmake
		WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}
		VERBATIM)
endif()
