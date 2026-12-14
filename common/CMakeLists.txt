function(winand_add_common target_name)
    file(GLOB_RECURSE WINAND_COMMON_SOURCES CONFIGURE_DEPENDS
        "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/src/*.c"
        "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/src/*.cpp"
    )

    file(GLOB_RECURSE WINAND_COMMON_HEADERS CONFIGURE_DEPENDS
        "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/include/*.h"
        "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/include/*.hpp"
    )

    add_library(${target_name} STATIC
        ${WINAND_COMMON_SOURCES}
        ${WINAND_COMMON_HEADERS}
    )

    target_include_directories(${target_name}
        PUBLIC
            "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/include"
        PRIVATE
            "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/src"
    )

    target_link_libraries(${target_name}
        PUBLIC
            advapi32
            bcrypt
    )
endfunction()

winand_add_common(winand_common)
winand_apply_defaults(winand_common)
# Debug launches can parse megabytes of verified translation plans. Optimize
# the shared JSON reader while retaining its debug information.
if(MSVC)
    set_property(SOURCE src/json.cpp APPEND PROPERTY COMPILE_OPTIONS "$<$<CONFIG:Debug>:/O2>")
endif()

add_executable(winand_common_tests tests/common_tests.cpp)
winand_apply_defaults(winand_common_tests)
target_link_libraries(winand_common_tests PRIVATE winand_common)
add_test(NAME winand_common.all COMMAND winand_common_tests)
