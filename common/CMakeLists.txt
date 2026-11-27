file(GLOB_RECURSE WINAND_COMMON_SOURCES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/src/*.c"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/*.cpp"
)

file(GLOB_RECURSE WINAND_COMMON_HEADERS CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/include/*.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/*.hpp"
)

add_library(winand_common STATIC
    ${WINAND_COMMON_SOURCES}
    ${WINAND_COMMON_HEADERS}
)

winand_apply_defaults(winand_common)

target_include_directories(winand_common
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
    PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
)

target_link_libraries(winand_common
    PUBLIC
        advapi32
)

add_executable(winand_common_tests tests/common_tests.cpp)
winand_apply_defaults(winand_common_tests)
target_link_libraries(winand_common_tests PRIVATE winand_common)
add_test(NAME winand_common.all COMMAND winand_common_tests)
