# cw32 follows the conventional public-header/private-implementation layout:
#   include/ -> consumer-visible headers, included relative to this directory
#   src/     -> implementation files, compiled into cw32 and private to it
set(CW32_PUBLIC_INCLUDE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/include")
set(CW32_PRIVATE_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/src")

file(GLOB_RECURSE CW32_SOURCES CONFIGURE_DEPENDS
    "${CW32_PRIVATE_SOURCE_DIR}/*.c"
    "${CW32_PRIVATE_SOURCE_DIR}/*.cc"
    "${CW32_PRIVATE_SOURCE_DIR}/*.cpp"
    "${CW32_PRIVATE_SOURCE_DIR}/*.cxx"
)
file(GLOB_RECURSE CW32_HEADERS CONFIGURE_DEPENDS
    "${CW32_PUBLIC_INCLUDE_DIR}/*.h"
    "${CW32_PUBLIC_INCLUDE_DIR}/*.hh"
    "${CW32_PUBLIC_INCLUDE_DIR}/*.hpp"
    "${CW32_PUBLIC_INCLUDE_DIR}/*.hxx"
)

add_library(cw32 STATIC ${CW32_SOURCES})
add_library(cw32::cw32 ALIAS cw32)

if(CW32_HEADERS)
    target_sources(cw32 PUBLIC
        FILE_SET HEADERS
        BASE_DIRS "${CW32_PUBLIC_INCLUDE_DIR}"
        FILES ${CW32_HEADERS}
    )
endif()
target_include_directories(cw32
    PUBLIC "${CW32_PUBLIC_INCLUDE_DIR}"
    PRIVATE "${CW32_PRIVATE_SOURCE_DIR}"
)
winand_apply_defaults(cw32)
