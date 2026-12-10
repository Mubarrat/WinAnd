file(GLOB_RECURSE WINAND_NAMESPACE_SOURCES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/src/*.c"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/*.cpp"
)
file(GLOB_RECURSE WINAND_NAMESPACE_HEADERS CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/include/*.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/*.hpp"
)

add_library(winandsys_ipc STATIC
    ${WINAND_NAMESPACE_SOURCES}
    ${WINAND_NAMESPACE_HEADERS}
)
winand_apply_defaults(winandsys_ipc)
target_include_directories(winandsys_ipc PUBLIC include)
target_link_libraries(winandsys_ipc PUBLIC advapi32 bcrypt ws2_32)

add_library(winandsys_ipc_static STATIC ${WINAND_NAMESPACE_SOURCES} ${WINAND_NAMESPACE_HEADERS})
winand_apply_defaults(winandsys_ipc_static)
target_include_directories(winandsys_ipc_static PUBLIC include)
target_link_libraries(winandsys_ipc_static PUBLIC advapi32 bcrypt ws2_32)
if(MSVC)
    set_property(TARGET winandsys_ipc_static PROPERTY MSVC_RUNTIME_LIBRARY
        "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

file(GLOB_RECURSE WINAND_BROKER_SOURCES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/tools/*.c"
    "${CMAKE_CURRENT_SOURCE_DIR}/tools/*.cpp"
)
add_executable(winandsys ${WINAND_BROKER_SOURCES})
winand_apply_defaults(winandsys)
target_link_libraries(winandsys PRIVATE winandsys_ipc)

file(GLOB_RECURSE WINAND_NAMESPACE_TEST_SOURCES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/*.cpp"
)
if(WINAND_NAMESPACE_TEST_SOURCES)
    add_executable(winandsys_tests ${WINAND_NAMESPACE_TEST_SOURCES})
    winand_apply_defaults(winandsys_tests)
    target_link_libraries(winandsys_tests PRIVATE winandsys_ipc)
    add_dependencies(winandsys_tests winandsys)
    add_test(NAME winandsys.binder_services COMMAND winandsys_tests --binder-unit)
    add_test(NAME winandsys.desktop_transport COMMAND winandsys_tests --desktop-transport-unit)
    add_test(NAME winandsys.runtime_namespace COMMAND winandsys_tests "$<TARGET_FILE:winandsys>")
    set_tests_properties(winandsys.desktop_transport PROPERTIES TIMEOUT 60)
endif()
