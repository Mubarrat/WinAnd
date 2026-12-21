# Enumerate the installed SDK's public header surface. This is an inventory
# input for coverage auditing; it does not claim to parse declarations.
if(NOT DEFINED CW32_SDK_INCLUDE_DIR)
	message(FATAL_ERROR "Set CW32_SDK_INCLUDE_DIR to the Include/<version> directory of the selected Windows SDK.")
endif()
if(NOT EXISTS "${CW32_SDK_INCLUDE_DIR}")
	message(FATAL_ERROR "Windows SDK include directory does not exist: ${CW32_SDK_INCLUDE_DIR}")
endif()

set(_roots um shared ucrt winrt)
set(_headers)
foreach(_root IN LISTS _roots)
	if(EXISTS "${CW32_SDK_INCLUDE_DIR}/${_root}")
		file(GLOB_RECURSE _found LIST_DIRECTORIES false
			"${CW32_SDK_INCLUDE_DIR}/${_root}/*.h"
			"${CW32_SDK_INCLUDE_DIR}/${_root}/*.hpp"
			"${CW32_SDK_INCLUDE_DIR}/${_root}/*.idl")
		list(APPEND _headers ${_found})
	endif()
endforeach()
list(REMOVE_DUPLICATES _headers)
list(SORT _headers)

get_filename_component(_sdk_version "${CW32_SDK_INCLUDE_DIR}" NAME)
set(_output "${CMAKE_CURRENT_BINARY_DIR}/coverage/sdk-${_sdk_version}-headers.txt")
file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/coverage")
file(WRITE "${_output}" "# Windows SDK header inventory: ${_sdk_version}\n")
foreach(_header IN LISTS _headers)
	file(RELATIVE_PATH _relative "${CW32_SDK_INCLUDE_DIR}" "${_header}")
	file(APPEND "${_output}" "${_relative}\n")
endforeach()
list(LENGTH _headers _count)
message(STATUS "Inventoried ${_count} SDK headers into ${_output}")
