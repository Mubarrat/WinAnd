add_library(winand_runtime SHARED src/runtime.cpp)
winand_apply_defaults(winand_runtime)
target_link_libraries(winand_runtime PRIVATE winand_framework winand_common
    d3d11 dxgi dcomp ole32 user32 shell32)
add_dependencies(winand_runtime libbionic-win)

add_library(winand_engine_fixture SHARED tests/engine_fixture.cpp)
winand_apply_defaults(winand_engine_fixture)
target_link_libraries(winand_engine_fixture PRIVATE winand_framework)
set(test_runtime_dir "${CMAKE_CURRENT_BINARY_DIR}/test-runtime")
set_target_properties(winand_engine_fixture PROPERTIES OUTPUT_NAME winand_art_bridge
    RUNTIME_OUTPUT_DIRECTORY "${test_runtime_dir}" ARCHIVE_OUTPUT_DIRECTORY "${test_runtime_dir}")

add_executable(winand_runtime_tests tests/runtime_tests.cpp)
winand_apply_defaults(winand_runtime_tests)
target_link_libraries(winand_runtime_tests PRIVATE winand_common)
add_custom_target(winand_runtime_test_dependencies
    DEPENDS winand_runtime winand_framework libbionic-win winand_engine_fixture
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different
        "$<TARGET_FILE:winand_runtime>" "$<TARGET_FILE:winand_framework>" "$<TARGET_FILE:libbionic-win>"
        "$<TARGET_FILE_DIR:winand_engine_fixture>")
add_dependencies(winand_runtime_tests winand_runtime_test_dependencies)
add_test(NAME winand_runtime.framework_handoff
    COMMAND winand_runtime_tests "$<TARGET_FILE_DIR:winand_engine_fixture>")

add_library(winand_elf STATIC src/elf_image.cpp)
winand_apply_defaults(winand_elf)
target_include_directories(winand_elf PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")

add_library(winand_art_bridge SHARED src/art_bridge.cpp)
winand_apply_defaults(winand_art_bridge)
target_link_libraries(winand_art_bridge PRIVATE winand_elf winand_framework winand_common)
add_dependencies(winand_runtime winand_art_bridge)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang" AND CMAKE_SIZEOF_VOID_P EQUAL 8 AND
   CMAKE_SYSTEM_PROCESSOR MATCHES "^(AMD64|amd64|x86_64)$")
    get_filename_component(compiler_dir "${CMAKE_CXX_COMPILER}" DIRECTORY)
    find_program(WINAND_ELF_TEST_CLANG NAMES clang HINTS "${compiler_dir}")
    find_program(WINAND_ELF_TEST_LLD NAMES ld.lld HINTS "${compiler_dir}")
    if(WINAND_ELF_TEST_CLANG AND WINAND_ELF_TEST_LLD)
        set(elf_fixture "${CMAKE_CURRENT_BINARY_DIR}/elf_fixture.so")
        add_custom_command(OUTPUT "${elf_fixture}"
            COMMAND "${WINAND_ELF_TEST_CLANG}" --target=x86_64-linux-gnu
                "--ld-path=${WINAND_ELF_TEST_LLD}" -ffreestanding -fno-stack-protector
                -fPIC -fvisibility=hidden -nostdlib -shared "-Wl,--hash-style=sysv,-z,separate-code"
                -o "${elf_fixture}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/elf_fixture.c"
            DEPENDS tests/elf_fixture.c VERBATIM)
        add_custom_target(winand_elf_fixture DEPENDS "${elf_fixture}")
        add_executable(winand_elf_tests tests/elf_tests.cpp)
        winand_apply_defaults(winand_elf_tests)
        target_link_libraries(winand_elf_tests PRIVATE winand_elf winand_common)
        add_dependencies(winand_elf_tests winand_elf_fixture)
        add_test(NAME winand_runtime.elf_execution COMMAND winand_elf_tests "${elf_fixture}")
        set(bionic_fixture "${CMAKE_CURRENT_BINARY_DIR}/bionic_fixture.so")
        add_custom_command(OUTPUT "${bionic_fixture}"
            COMMAND "${WINAND_ELF_TEST_CLANG}" --target=x86_64-linux-gnu
                "--ld-path=${WINAND_ELF_TEST_LLD}" -ffreestanding -fno-stack-protector
                -DWINAND_BIONIC_FIXTURE -fPIC -fvisibility=hidden -nostdlib -shared
                "-Wl,--hash-style=sysv,-z,separate-code,--pack-dyn-relocs=relr,--use-android-relr-tags"
                -o "${bionic_fixture}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/elf_fixture.c"
            DEPENDS tests/elf_fixture.c VERBATIM)
        add_custom_target(winand_bionic_fixture DEPENDS "${bionic_fixture}")
        target_compile_definitions(winand_engine_fixture PRIVATE WINAND_TEST_ELF_ENGINE)
        target_link_libraries(winand_engine_fixture PRIVATE winand_elf)
        add_dependencies(winand_runtime_tests winand_bionic_fixture)
        add_test(NAME winand_runtime.native_guest_window
            COMMAND winand_runtime_tests "$<TARGET_FILE_DIR:winand_engine_fixture>" "${bionic_fixture}")
        set_tests_properties(winand_runtime.native_guest_window PROPERTIES TIMEOUT 20)
    endif()
endif()
