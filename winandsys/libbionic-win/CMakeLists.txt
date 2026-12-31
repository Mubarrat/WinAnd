file(GLOB_RECURSE BIONIC_SOURCES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/src/*.c"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/*.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/*.S"
)

file(GLOB_RECURSE BIONIC_HEADERS CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/include/*.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/*.hpp"
)

add_library(libbionic-win SHARED
    ${BIONIC_SOURCES}
    ${BIONIC_HEADERS}
    src/libc/libc.def
)

winand_apply_defaults(libbionic-win)

target_include_directories(libbionic-win
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
    PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
)

# WaitOnAddress / WakeByAddress* require Synchronization.lib; BCrypt for /dev/urandom
target_link_libraries(libbionic-win PRIVATE
    winand_common
    winandsys_ipc
    ntdll
    ws2_32
    iphlpapi
    synchronization
    shell32
    bcrypt
)

target_compile_definitions(libbionic-win
    PRIVATE LIBBIONIC_WIN_BUILDING_DLL
    PUBLIC _CRT_DECLARE_NONSTDC_NAMES=0
)

# --- Tests for libbionic-win ---
file(GLOB_RECURSE BIONIC_TEST_SOURCES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/*.cpp"
)

if(BIONIC_TEST_SOURCES)
    add_executable(libbionic-win_tests
        ${BIONIC_TEST_SOURCES}
        src/libc/vfs/path.cpp
        src/libc/vfs/proc.cpp
        src/libc/bionic_config.cpp
    )

    winand_apply_defaults(libbionic-win_tests)

    target_include_directories(libbionic-win_tests PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
    )

    target_link_libraries(libbionic-win_tests PRIVATE
        libbionic-win
        winand_common
        synchronization
        ws2_32
        bcrypt
        shell32
    )

    add_test(NAME libbionic-win.all COMMAND libbionic-win_tests)
    set_tests_properties(libbionic-win.all PROPERTIES TIMEOUT 30)
    add_test(NAME libbionic-win.pthread_barrier COMMAND libbionic-win_tests --pthread-barrier)
    set_tests_properties(libbionic-win.pthread_barrier PROPERTIES TIMEOUT 10)
    add_test(NAME libbionic-win.wuge_jit_identity
        COMMAND libbionic-win_tests --wuge-jit-identity)
    set_tests_properties(libbionic-win.wuge_jit_identity PROPERTIES TIMEOUT 30)
endif()

add_executable(libbionic_win_process_start_tests tests/libc/process_start.cpp)
winand_apply_defaults(libbionic_win_process_start_tests)
target_include_directories(libbionic_win_process_start_tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(libbionic_win_process_start_tests PRIVATE libbionic-win)
add_test(NAME libbionic-win.process_start COMMAND libbionic_win_process_start_tests)

add_executable(libbionic_win_runtime_api_tests runtime_api_tests.cpp)
winand_apply_defaults(libbionic_win_runtime_api_tests)
target_include_directories(libbionic_win_runtime_api_tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(libbionic_win_runtime_api_tests PRIVATE libbionic-win)
add_test(NAME libbionic-win.runtime_api COMMAND libbionic_win_runtime_api_tests)
