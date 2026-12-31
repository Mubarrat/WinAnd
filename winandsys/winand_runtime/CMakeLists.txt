include(FetchContent)

# WUGE decodes guest bytes in-process. Pin both upstream projects to immutable
# commits so every runtime and preparation build uses the same x86 semantics.
set(ZYCORE_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(ZYCORE_BUILD_TESTS OFF CACHE BOOL "" FORCE)
FetchContent_Declare(wuge_zycore
    GIT_REPOSITORY https://github.com/zyantific/zycore-c.git
    GIT_TAG 0b2432ced0884fd152b471d97ecf0258ff4d859f
    GIT_SHALLOW FALSE)
FetchContent_MakeAvailable(wuge_zycore)

set(ZYAN_ZYCORE_PATH "${wuge_zycore_SOURCE_DIR}" CACHE PATH "Zydis Zycore source" FORCE)
set(ZYDIS_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(ZYDIS_BUILD_TOOLS OFF CACHE BOOL "" FORCE)
set(ZYDIS_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(ZYDIS_FEATURE_ENCODER OFF CACHE BOOL "" FORCE)
set(ZYDIS_FEATURE_FORMATTER OFF CACHE BOOL "" FORCE)
FetchContent_Declare(wuge_zydis
    GIT_REPOSITORY https://github.com/zyantific/zydis.git
    GIT_TAG a2278f1d254e492f6a6b39f6cb5d1f5d515659dc
    GIT_SHALLOW FALSE)
FetchContent_MakeAvailable(wuge_zydis)

add_library(winand_guest_instruction_decoder STATIC
    src/guest_instruction_decoder.cpp)
winand_apply_defaults(winand_guest_instruction_decoder)
target_include_directories(winand_guest_instruction_decoder PUBLIC include)
target_include_directories(winand_guest_instruction_decoder PRIVATE
    "${PROJECT_SOURCE_DIR}/common/include")
target_link_libraries(winand_guest_instruction_decoder PUBLIC Zydis)

add_library(winand_guest_pc_map STATIC src/guest_pc_map.cpp)
winand_apply_defaults(winand_guest_pc_map)
target_include_directories(winand_guest_pc_map PUBLIC include)

add_library(winand_guest_segment_base_thunk STATIC src/guest_segment_base_thunk.cpp)
winand_apply_defaults(winand_guest_segment_base_thunk)
target_include_directories(winand_guest_segment_base_thunk PUBLIC include)

# Producer-independent semantic translation linked by preparation and runtime.
add_library(winand_guest_instruction_translation STATIC
    src/guest_instruction_translation.cpp)
winand_apply_defaults(winand_guest_instruction_translation)
target_include_directories(winand_guest_instruction_translation PUBLIC include
    "${PROJECT_SOURCE_DIR}/winandsys/libbionic-win/include")
target_include_directories(winand_guest_instruction_translation PRIVATE
    "${PROJECT_SOURCE_DIR}/common/include")
target_link_libraries(winand_guest_instruction_translation PUBLIC
    winand_guest_instruction_decoder winand_guest_segment_base_thunk)

# The standalone CLI uses the static CRT in Release and the Debug CRT in
# Debug. Build a translator dependency chain with the same configuration so
# the CLI never mixes CRT ABIs with its translator objects.
if(MSVC)
    set(WINAND_CLI_MSVC_RUNTIME_LIBRARY
        "$<IF:$<CONFIG:Release>,MultiThreaded,$<IF:$<CONFIG:Debug>,MultiThreadedDebugDLL,MultiThreadedDLL>>")
    function(winand_add_cli_crt_variant variant original)
        get_target_property(source_dir "${original}" SOURCE_DIR)
        get_target_property(sources "${original}" SOURCES)
        if(NOT sources)
            message(FATAL_ERROR "Cannot clone sources for ${original}")
        endif()
        set(absolute_sources "")
        foreach(source IN LISTS sources)
            if(IS_ABSOLUTE "${source}" OR "${source}" MATCHES "^\\$<")
                list(APPEND absolute_sources "${source}")
            else()
                list(APPEND absolute_sources "${source_dir}/${source}")
            endif()
        endforeach()
        add_library("${variant}" STATIC ${absolute_sources})
        get_target_property(include_directories "${original}" INCLUDE_DIRECTORIES)
        if(include_directories)
            target_include_directories("${variant}" PRIVATE ${include_directories})
        endif()
        get_target_property(interface_includes "${original}" INTERFACE_INCLUDE_DIRECTORIES)
        if(interface_includes)
            target_include_directories("${variant}" PUBLIC ${interface_includes})
        endif()
        foreach(property IN ITEMS COMPILE_DEFINITIONS COMPILE_OPTIONS COMPILE_FEATURES)
            get_target_property(value "${original}" "${property}")
            if(NOT value)
                continue()
            endif()
            if(property STREQUAL "COMPILE_DEFINITIONS")
                target_compile_definitions("${variant}" PRIVATE ${value})
            elseif(property STREQUAL "COMPILE_OPTIONS")
                target_compile_options("${variant}" PRIVATE ${value})
            else()
                target_compile_features("${variant}" PRIVATE ${value})
            endif()
        endforeach()
        get_target_property(interface_definitions "${original}" INTERFACE_COMPILE_DEFINITIONS)
        if(interface_definitions)
            target_compile_definitions("${variant}" PUBLIC ${interface_definitions})
        endif()
        get_target_property(interface_options "${original}" INTERFACE_COMPILE_OPTIONS)
        if(interface_options)
            target_compile_options("${variant}" PUBLIC ${interface_options})
        endif()
        get_target_property(interface_features "${original}" INTERFACE_COMPILE_FEATURES)
        if(interface_features)
            target_compile_features("${variant}" PUBLIC ${interface_features})
        endif()
        set_property(TARGET "${variant}" PROPERTY MSVC_RUNTIME_LIBRARY
            "${WINAND_CLI_MSVC_RUNTIME_LIBRARY}")
    endfunction()

    winand_add_cli_crt_variant(winand_zycore_cli Zycore)
    winand_add_cli_crt_variant(winand_zydis_cli Zydis)
    target_link_libraries(winand_zydis_cli PUBLIC winand_zycore_cli)

    add_library(winand_guest_instruction_decoder_cli STATIC
        src/guest_instruction_decoder.cpp)
    winand_apply_defaults(winand_guest_instruction_decoder_cli)
    target_include_directories(winand_guest_instruction_decoder_cli PUBLIC include)
    target_include_directories(winand_guest_instruction_decoder_cli PRIVATE
        "${PROJECT_SOURCE_DIR}/common/include")
    target_link_libraries(winand_guest_instruction_decoder_cli PUBLIC winand_zydis_cli)
    set_property(TARGET winand_guest_instruction_decoder_cli PROPERTY MSVC_RUNTIME_LIBRARY
        "${WINAND_CLI_MSVC_RUNTIME_LIBRARY}")

    add_library(winand_guest_segment_base_thunk_cli STATIC src/guest_segment_base_thunk.cpp)
    winand_apply_defaults(winand_guest_segment_base_thunk_cli)
    target_include_directories(winand_guest_segment_base_thunk_cli PUBLIC include)
    set_property(TARGET winand_guest_segment_base_thunk_cli PROPERTY MSVC_RUNTIME_LIBRARY
        "${WINAND_CLI_MSVC_RUNTIME_LIBRARY}")

    add_library(winand_guest_instruction_translation_cli STATIC
        src/guest_instruction_translation.cpp)
    winand_apply_defaults(winand_guest_instruction_translation_cli)
    target_include_directories(winand_guest_instruction_translation_cli PUBLIC include
        "${PROJECT_SOURCE_DIR}/winandsys/libbionic-win/include")
    target_include_directories(winand_guest_instruction_translation_cli PRIVATE
        "${PROJECT_SOURCE_DIR}/common/include")
    target_link_libraries(winand_guest_instruction_translation_cli PUBLIC
        winand_guest_instruction_decoder_cli winand_guest_segment_base_thunk_cli)
    set_property(TARGET winand_guest_instruction_translation_cli PROPERTY MSVC_RUNTIME_LIBRARY
        "${WINAND_CLI_MSVC_RUNTIME_LIBRARY}")
endif()

add_library(winand_guest_code_translator STATIC src/guest_code_translator.cpp)
winand_apply_defaults(winand_guest_code_translator)
target_include_directories(winand_guest_code_translator PUBLIC include)
target_link_libraries(winand_guest_code_translator PUBLIC
    winand_guest_instruction_translation libbionic-win)

add_executable(winand_guest_instruction_decoder_tests
    tests/guest_instruction_decoder_tests.cpp)
winand_apply_defaults(winand_guest_instruction_decoder_tests)
target_include_directories(winand_guest_instruction_decoder_tests PRIVATE include)
target_link_libraries(winand_guest_instruction_decoder_tests PRIVATE
    winand_guest_instruction_translation)
add_test(NAME winand_runtime.guest_instruction_decoder
    COMMAND winand_guest_instruction_decoder_tests)

add_executable(winand_guest_memory_tests
	tests/guest_memory_tests.cpp)
winand_apply_defaults(winand_guest_memory_tests)
target_include_directories(winand_guest_memory_tests PRIVATE
	include
	"${PROJECT_SOURCE_DIR}/winandsys/libbionic-win/include")
target_link_libraries(winand_guest_memory_tests PRIVATE
	winand_guest_instruction_translation)
add_test(NAME winand_runtime.guest_memory
	COMMAND winand_guest_memory_tests)

add_executable(winand_guest_pc_map_tests tests/guest_pc_map_tests.cpp)
winand_apply_defaults(winand_guest_pc_map_tests)
target_include_directories(winand_guest_pc_map_tests PRIVATE include)
target_link_libraries(winand_guest_pc_map_tests PRIVATE winand_guest_pc_map)
add_test(NAME winand_runtime.guest_pc_map COMMAND winand_guest_pc_map_tests)

add_executable(winand_guest_code_translator_tests tests/guest_code_translator_tests.cpp)
winand_apply_defaults(winand_guest_code_translator_tests)
target_include_directories(winand_guest_code_translator_tests PRIVATE include)
target_include_directories(winand_guest_code_translator_tests PRIVATE
    "${PROJECT_SOURCE_DIR}/winandsys/libbionic-win/include")
target_link_libraries(winand_guest_code_translator_tests PRIVATE
    winand_guest_code_translator libbionic-win)
add_test(NAME winand_runtime.guest_code_translator
    COMMAND winand_guest_code_translator_tests)
add_test(NAME winand_runtime.wuge_native_import_dispatch
    COMMAND winand_guest_code_translator_tests --native-import-dispatch)

add_executable(winand_guest_segment_base_thunk_tests
    tests/guest_segment_base_thunk_tests.cpp)
winand_apply_defaults(winand_guest_segment_base_thunk_tests)
target_include_directories(winand_guest_segment_base_thunk_tests PRIVATE include)
target_link_libraries(winand_guest_segment_base_thunk_tests PRIVATE
    winand_guest_segment_base_thunk)
add_test(NAME winand_runtime.guest_segment_base_thunk
    COMMAND winand_guest_segment_base_thunk_tests)

add_library(winand_runtime SHARED src/runtime.cpp)
winand_apply_defaults(winand_runtime)
target_link_libraries(winand_runtime PRIVATE winand_framework winand_common
    winandsys_ipc user32 version)
add_dependencies(winand_runtime libbionic-win)

add_library(winand_engine_fixture SHARED tests/engine_fixture.cpp)
winand_apply_defaults(winand_engine_fixture)
target_link_libraries(winand_engine_fixture PRIVATE winand_framework)
set(test_runtime_dir "${CMAKE_CURRENT_BINARY_DIR}/test-runtime")
set_target_properties(winand_engine_fixture PROPERTIES OUTPUT_NAME winand_art_bridge
    RUNTIME_OUTPUT_DIRECTORY "${test_runtime_dir}" ARCHIVE_OUTPUT_DIRECTORY "${test_runtime_dir}")
add_dependencies(winand_framework_tests winand_engine_fixture)
add_test(NAME winand_runtime.direct_composition
    COMMAND winand_framework_tests --direct "$<TARGET_FILE_DIR:winand_engine_fixture>")
set_tests_properties(winand_runtime.direct_composition PROPERTIES TIMEOUT 20)
add_test(NAME winand_runtime.software_frame_visibility
    COMMAND winand_framework_tests --direct "$<TARGET_FILE_DIR:winand_engine_fixture>" --software)
set_tests_properties(winand_runtime.software_frame_visibility PROPERTIES TIMEOUT 20)
add_test(NAME winand_runtime.framework_wake
    COMMAND winand_framework_tests --wake "$<TARGET_FILE_DIR:winand_engine_fixture>")

add_executable(winand_runtime_tests tests/runtime_tests.cpp ../winand_framework/src/menu.cpp)
winand_apply_defaults(winand_runtime_tests)
target_link_libraries(winand_runtime_tests PRIVATE winand_common user32 comctl32 gdi32)
set(runtime_fixture_stamp "${test_runtime_dir}/dependencies-$<CONFIG>.stamp")
add_custom_command(OUTPUT "${runtime_fixture_stamp}"
    DEPENDS winand_runtime winand_framework libbionic-win winand_engine_fixture
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different
        "$<TARGET_FILE:winand_runtime>" "$<TARGET_FILE:winand_framework>" "$<TARGET_FILE:libbionic-win>"
        "$<TARGET_FILE_DIR:winand_engine_fixture>"
    COMMAND "${CMAKE_COMMAND}" -E touch "${runtime_fixture_stamp}"
    VERBATIM)
add_custom_target(winand_runtime_test_dependencies DEPENDS "${runtime_fixture_stamp}")
add_dependencies(winand_runtime_tests winand_runtime_test_dependencies)
add_test(NAME winand_runtime.framework_handoff
    COMMAND winand_runtime_tests "$<TARGET_FILE_DIR:winand_engine_fixture>")

add_library(winand_elf STATIC
    src/elf_image.cpp src/elf_bundle.cpp
    src/prepared_tls_plan.cpp src/prepared_syscall_plan.cpp
    src/guest_execution_admission.cpp)
winand_apply_defaults(winand_elf)
target_include_directories(winand_elf PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_include_directories(winand_elf PRIVATE "${PROJECT_SOURCE_DIR}/common/include")
target_link_libraries(winand_elf PRIVATE libbionic-win winand_common bcrypt
    winand_guest_code_translator winand_guest_instruction_translation)
target_include_directories(winand_elf PRIVATE "${PROJECT_SOURCE_DIR}/common/include")

add_executable(winand_elf_unwind_ranges_tests tests/elf_unwind_ranges_tests.cpp)
winand_apply_defaults(winand_elf_unwind_ranges_tests)
target_include_directories(winand_elf_unwind_ranges_tests PRIVATE include)
add_test(NAME winand_runtime.elf_unwind_ranges COMMAND winand_elf_unwind_ranges_tests)

add_executable(winand_elf_page_protection_tests tests/elf_page_protection_tests.cpp)
winand_apply_defaults(winand_elf_page_protection_tests)
target_include_directories(winand_elf_page_protection_tests PRIVATE include)
add_test(NAME winand_runtime.elf_page_protection COMMAND winand_elf_page_protection_tests)

add_executable(winand_elf_export_index_tests tests/elf_export_index_tests.cpp)
winand_apply_defaults(winand_elf_export_index_tests)
target_include_directories(winand_elf_export_index_tests PRIVATE include)
add_test(NAME winand_runtime.elf_export_index COMMAND winand_elf_export_index_tests)

add_executable(winand_guest_fs_patch_tests tests/guest_fs_patch_tests.cpp)
winand_apply_defaults(winand_guest_fs_patch_tests)
target_include_directories(winand_guest_fs_patch_tests PRIVATE include)
target_link_libraries(winand_guest_fs_patch_tests PRIVATE
    winand_guest_instruction_translation)
add_test(NAME winand_runtime.guest_fs_patch COMMAND winand_guest_fs_patch_tests)

add_executable(winand_guest_fast_path_tests tests/guest_fast_path_tests.cpp)
winand_apply_defaults(winand_guest_fast_path_tests)
target_include_directories(winand_guest_fast_path_tests PRIVATE include "${PROJECT_SOURCE_DIR}/common/include")
add_test(NAME winand_runtime.guest_fast_path COMMAND winand_guest_fast_path_tests)

add_executable(winand_guest_thread_state_tests tests/guest_thread_state_tests.cpp)
winand_apply_defaults(winand_guest_thread_state_tests)
target_include_directories(winand_guest_thread_state_tests PRIVATE
    include "${PROJECT_SOURCE_DIR}/common/include"
    "${PROJECT_SOURCE_DIR}/winandsys/libbionic-win/include")
target_link_libraries(winand_guest_thread_state_tests PRIVATE libbionic-win)
add_test(NAME winand_runtime.guest_thread_state COMMAND winand_guest_thread_state_tests)

add_executable(winand_runtime_property_tests
    tests/art_runtime_properties_tests.cpp
    src/art_runtime_properties.cpp)
winand_apply_defaults(winand_runtime_property_tests)
target_include_directories(winand_runtime_property_tests PRIVATE
    src "${PROJECT_SOURCE_DIR}/winandsys/libbionic-win/include")
target_link_libraries(winand_runtime_property_tests PRIVATE libbionic-win)
add_test(NAME winand_runtime.broker_service_manager
    COMMAND winand_runtime_property_tests)

add_executable(winand_art_vm_session_tests
    tests/art_vm_session_tests.cpp
    src/art_vm_startup.cpp)
winand_apply_defaults(winand_art_vm_session_tests)
target_include_directories(winand_art_vm_session_tests PRIVATE
    src include "${PROJECT_SOURCE_DIR}/winandsys/libbionic-win/include"
    "${PROJECT_SOURCE_DIR}/common/include")
target_link_libraries(winand_art_vm_session_tests PRIVATE libbionic-win winand_common)
add_test(NAME winand_runtime.art_vm_session COMMAND winand_art_vm_session_tests)
add_test(NAME winand_runtime.art_boot_files COMMAND winand_art_vm_session_tests --boot-files)

add_executable(winand_runtime_dex_source_tests
    tests/app_dex_file_tests.cpp
    src/app_dex_file.cpp)
winand_apply_defaults(winand_runtime_dex_source_tests)
target_include_directories(winand_runtime_dex_source_tests PRIVATE
    src "${PROJECT_SOURCE_DIR}/winandsys/libbionic-win/include")
target_link_libraries(winand_runtime_dex_source_tests PRIVATE libbionic-win bcrypt)
add_test(NAME winand_runtime.dex_source_readonly COMMAND winand_runtime_dex_source_tests)

add_executable(winand_runtime_app_config_tests
    tests/app_config_tests.cpp
    src/app_config.cpp)
winand_apply_defaults(winand_runtime_app_config_tests)
target_include_directories(winand_runtime_app_config_tests PRIVATE
    src "${PROJECT_SOURCE_DIR}/common/include")
target_link_libraries(winand_runtime_app_config_tests PRIVATE winand_common)
add_test(NAME winand_runtime.app_config COMMAND winand_runtime_app_config_tests)

add_executable(winand_runtime_app_oat_cache_tests
    tests/app_oat_cache_tests.cpp
    src/app_oat_cache.cpp)
winand_apply_defaults(winand_runtime_app_oat_cache_tests)
target_include_directories(winand_runtime_app_oat_cache_tests PRIVATE src)
target_link_libraries(winand_runtime_app_oat_cache_tests PRIVATE bcrypt)
add_test(NAME winand_runtime.app_oat_cache COMMAND winand_runtime_app_oat_cache_tests)

add_executable(winand_runtime_app_oat_inputs_tests
    tests/app_oat_inputs_tests.cpp
    src/app_oat_inputs.cpp)
winand_apply_defaults(winand_runtime_app_oat_inputs_tests)
target_include_directories(winand_runtime_app_oat_inputs_tests PRIVATE src)
add_test(NAME winand_runtime.app_oat_inputs COMMAND winand_runtime_app_oat_inputs_tests)

add_executable(winand_guest_process_start_tests
    tests/guest_process_start_tests.cpp
    src/guest_process_start.cpp)
winand_apply_defaults(winand_guest_process_start_tests)
target_include_directories(winand_guest_process_start_tests PRIVATE src include
    "${PROJECT_SOURCE_DIR}/common/include")
target_link_libraries(winand_guest_process_start_tests PRIVATE winand_elf winand_common
    libbionic-win bcrypt)

add_executable(winand_runtime_input_mapping_tests tests/art_input_mapping_tests.cpp)
winand_apply_defaults(winand_runtime_input_mapping_tests)
target_include_directories(winand_runtime_input_mapping_tests PRIVATE src)
add_test(NAME winand_runtime.input_mapping COMMAND winand_runtime_input_mapping_tests)

add_executable(winand_runtime_art_guest_paths_tests tests/art_guest_paths_tests.cpp)
winand_apply_defaults(winand_runtime_art_guest_paths_tests)
target_include_directories(winand_runtime_art_guest_paths_tests PRIVATE src)
add_test(NAME winand_runtime.art_guest_oat_paths COMMAND winand_runtime_art_guest_paths_tests)

add_executable(winand_runtime_prepared_syscall_plan_tests
    tests/prepared_syscall_plan_tests.cpp src/prepared_syscall_plan.cpp)
winand_apply_defaults(winand_runtime_prepared_syscall_plan_tests)
target_include_directories(winand_runtime_prepared_syscall_plan_tests PRIVATE
    include src "${PROJECT_SOURCE_DIR}/common/include")
target_link_libraries(winand_runtime_prepared_syscall_plan_tests PRIVATE bcrypt)
add_test(NAME winand_runtime.prepared_syscall_plan
    COMMAND winand_runtime_prepared_syscall_plan_tests)

add_executable(winand_runtime_guest_execution_admission_tests
    tests/guest_execution_admission_tests.cpp)
winand_apply_defaults(winand_runtime_guest_execution_admission_tests)
target_include_directories(winand_runtime_guest_execution_admission_tests PRIVATE
    include tests "${PROJECT_SOURCE_DIR}/common/include")
target_link_libraries(winand_runtime_guest_execution_admission_tests PRIVATE
    winand_elf winand_common bcrypt)
add_test(NAME winand_runtime.guest_execution_admission
    COMMAND winand_runtime_guest_execution_admission_tests)

add_executable(winand_runtime_prepared_tls_plan_tests
    tests/prepared_tls_plan_tests.cpp src/prepared_tls_plan.cpp)
winand_apply_defaults(winand_runtime_prepared_tls_plan_tests)
target_include_directories(winand_runtime_prepared_tls_plan_tests PRIVATE
    include src "${PROJECT_SOURCE_DIR}/common/include")
target_link_libraries(winand_runtime_prepared_tls_plan_tests PRIVATE bcrypt)
add_test(NAME winand_runtime.prepared_tls_plan
    COMMAND winand_runtime_prepared_tls_plan_tests)

add_library(winand_art_bridge SHARED src/art_bridge.cpp src/art_input_dispatcher.cpp
    src/art_software_renderer.cpp src/app_config.cpp src/app_oat_cache.cpp
    src/app_dex_file.cpp src/app_oat_inputs.cpp src/guest_process_start.cpp src/guest_fips.cpp
    src/art_runtime_properties.cpp src/art_vm_startup.cpp src/angle_egl_bridge.cpp)
winand_apply_defaults(winand_art_bridge)
target_link_libraries(winand_art_bridge PRIVATE winand_elf winand_framework winand_common
    winandsys_ipc libbionic-win winand_guest_code_translator bcrypt version)
add_dependencies(winand_runtime winand_art_bridge)
add_executable(winand_aot_worker tools/aot_worker.cpp)
winand_apply_defaults(winand_aot_worker)
target_include_directories(winand_aot_worker PRIVATE include)
target_link_libraries(winand_aot_worker PRIVATE winand_art_bridge winand_common winand_elf)
get_filename_component(winand_compiler_bin "${CMAKE_CXX_COMPILER}" DIRECTORY)
find_program(WINAND_BUNDLED_OBJDUMP NAMES llvm-objdump HINTS "${winand_compiler_bin}" REQUIRED)
find_program(WINAND_BUNDLED_READOBJ NAMES llvm-readobj HINTS "${winand_compiler_bin}" REQUIRED)
if(MSVC)
    install(FILES "${WINAND_BUNDLED_OBJDUMP}" "${WINAND_BUNDLED_READOBJ}"
        DESTINATION winandsys/bin
        CONFIGURATIONS Release)
endif()
if(WINAND_ANGLE_PACKAGE_ROOT)
    # Generate the list from the installed Khronos declarations. The C++ compiler
    # derives each ABI wrapper's complete signature from the same header.
    set(gles_header "${WINAND_ANGLE_PACKAGE_ROOT}/include/GLES3/gl32.h")
    set(gles_extension_header "${WINAND_ANGLE_PACKAGE_ROOT}/include/GLES2/gl2ext.h")
    set(angle_extension_header "${WINAND_ANGLE_PACKAGE_ROOT}/include/GLES2/gl2ext_angle.h")
    file(STRINGS "${gles_header}" gles_prototypes REGEX "GL_APIENTRY[ \t]+gl[A-Za-z0-9_]+")
    file(STRINGS "${gles_extension_header}" gles_extension_prototypes
        REGEX "GL_APIENTRY[ \t]+gl[A-Za-z0-9_]+")
    file(STRINGS "${angle_extension_header}" angle_extension_prototypes
        REGEX "GL_APIENTRY[ \t]+gl[A-Za-z0-9_]+")
    list(APPEND gles_prototypes ${gles_extension_prototypes} ${angle_extension_prototypes})
    set(gles_function_names "")
    foreach(prototype IN LISTS gles_prototypes)
        if(prototype MATCHES "GL_APIENTRY[ \t]+(gl[A-Za-z0-9_]+)")
            list(APPEND gles_function_names "${CMAKE_MATCH_1}")
        endif()
    endforeach()
    list(REMOVE_DUPLICATES gles_function_names)
    set(gles_symbols "")
    foreach(function_name IN LISTS gles_function_names)
        string(APPEND gles_symbols "WINAND_GL(${function_name})\n")
    endforeach()
    file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/gles_symbols.inc"
        CONTENT "@gles_symbols@" @ONLY)
    target_include_directories(winand_art_bridge PRIVATE
        "${WINAND_ANGLE_PACKAGE_ROOT}/include" "${CMAKE_CURRENT_BINARY_DIR}")
    target_compile_definitions(winand_art_bridge PRIVATE WINAND_ANGLE_HWUI)
    add_custom_command(TARGET winand_art_bridge POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E make_directory "$<TARGET_FILE_DIR:winand_art_bridge>/angle"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "$<IF:$<CONFIG:Debug>,${WINAND_ANGLE_PACKAGE_ROOT}/debug/bin/libEGL.dll,${WINAND_ANGLE_PACKAGE_ROOT}/bin/libEGL.dll>"
            "$<TARGET_FILE_DIR:winand_art_bridge>/angle/libEGL.dll"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "$<IF:$<CONFIG:Debug>,${WINAND_ANGLE_PACKAGE_ROOT}/debug/bin/libGLESv2.dll,${WINAND_ANGLE_PACKAGE_ROOT}/bin/libGLESv2.dll>"
            "$<TARGET_FILE_DIR:winand_art_bridge>/angle/libGLESv2.dll"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "$<IF:$<CONFIG:Debug>,${WINAND_ANGLE_PACKAGE_ROOT}/debug/bin/libzd.dll,${WINAND_ANGLE_PACKAGE_ROOT}/bin/libz.dll>"
            "$<TARGET_FILE_DIR:winand_art_bridge>/angle/$<IF:$<CONFIG:Debug>,libzd.dll,libz.dll>"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "${WINAND_ANGLE_PACKAGE_ROOT}/share/angle/copyright"
            "$<TARGET_FILE_DIR:winand_art_bridge>/angle/ANGLE-COPYRIGHT"
        VERBATIM)
endif()

add_executable(winand_native_prep tools/prepare_aot.cpp tools/aosp_symbol_archive.cpp
    src/guest_fips.cpp
    "${PROJECT_SOURCE_DIR}/winand/winand/src/zip_inflate.cpp"
    "${PROJECT_SOURCE_DIR}/winand/winand/src/elf_function_ranges.cpp"
    "${PROJECT_SOURCE_DIR}/winand/winand/src/native_preparation.cpp")
winand_apply_defaults(winand_native_prep)
target_include_directories(winand_native_prep PRIVATE
    include
    "${PROJECT_SOURCE_DIR}/common/include"
    "${PROJECT_SOURCE_DIR}/winand/winand/include"
    "${PROJECT_SOURCE_DIR}/winand/winand/src")
target_link_libraries(winand_native_prep PRIVATE winand_common
    winand_guest_instruction_translation bcrypt winhttp)
add_custom_command(TARGET winand_native_prep POST_BUILD
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different
        "${WINAND_BUNDLED_OBJDUMP}"
        "$<TARGET_FILE_DIR:winand_native_prep>/llvm-objdump.exe"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different
        "${WINAND_BUNDLED_READOBJ}"
        "$<TARGET_FILE_DIR:winand_native_prep>/llvm-readobj.exe"
    VERBATIM)
# The prep tool is bundled with the CLI: its plan modes need no winandsys
# runtime. Only capture-bundle loads the ART bridge, resolved explicitly
# from the runtime layout at capture time. No runtime DLLs are staged
# beside winand.exe.
add_custom_target(winand_package_tools
    COMMAND "${CMAKE_COMMAND}" -E make_directory "$<TARGET_FILE_DIR:winand>"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different
        "$<TARGET_FILE:winand_native_prep>" "$<TARGET_FILE_DIR:winand>/winand_native_prep.exe"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different
        "${WINAND_BUNDLED_OBJDUMP}" "$<TARGET_FILE_DIR:winand>/llvm-objdump.exe"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different
        "${WINAND_BUNDLED_READOBJ}" "$<TARGET_FILE_DIR:winand>/llvm-readobj.exe"
    DEPENDS winand_native_prep "${WINAND_BUNDLED_OBJDUMP}" "${WINAND_BUNDLED_READOBJ}"
    VERBATIM)
add_dependencies(winand winand_package_tools)
set(WINAND_ANDROID_UNWIND_ARCHIVE "" CACHE FILEPATH "Android x86-64 libunwind-exported.a")
if(NOT WINAND_ANDROID_UNWIND_ARCHIVE)
    set(unwind_input "${CMAKE_CURRENT_BINARY_DIR}/guest-unwind-input")
    set(unwind_fetch "${CMAKE_CURRENT_SOURCE_DIR}/../cmake/FetchGuestUnwind.cmake")
    set(unwind_input_stamp "${CMAKE_CURRENT_BINARY_DIR}/guest-unwind-input.stamp")
    add_custom_command(OUTPUT "${unwind_input_stamp}"
        COMMAND "${CMAKE_COMMAND}" "-DDESTINATION=${unwind_input}" -P "${unwind_fetch}"
        COMMAND "${CMAKE_COMMAND}" -E touch "${unwind_input_stamp}"
        DEPENDS "${unwind_fetch}" VERBATIM)
    set(WINAND_ANDROID_UNWIND_ARCHIVE "${unwind_input}/libunwind-exported.a")
    set(unwind_archive_dependency "${unwind_input_stamp}")
    set(unwind_notice_command COMMAND "${CMAKE_COMMAND}" -E copy_if_different
        "${unwind_input}/NOTICE" "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/android/libwinand-unwind.NOTICE")
else()
    set(unwind_archive_dependency "${WINAND_ANDROID_UNWIND_ARCHIVE}")
endif()
if(WINAND_ANDROID_UNWIND_ARCHIVE)
    get_filename_component(unwind_compiler_dir "${CMAKE_CXX_COMPILER}" DIRECTORY)
    find_program(WINAND_UNWIND_LLD NAMES ld.lld HINTS "${unwind_compiler_dir}" REQUIRED)
    find_program(WINAND_UNWIND_OBJDUMP NAMES llvm-objdump HINTS "${unwind_compiler_dir}" REQUIRED)
    set(guest_unwinder "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/android/libwinand-unwind.so")
    add_custom_command(OUTPUT "${guest_unwinder}"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/android"
        COMMAND "${WINAND_UNWIND_LLD}" -shared --hash-style=both --eh-frame-hdr -z separate-code
            -soname libwinand-unwind.so
            -o "${guest_unwinder}" --whole-archive "${WINAND_ANDROID_UNWIND_ARCHIVE}" --no-whole-archive
        ${unwind_notice_command}
        DEPENDS "${unwind_archive_dependency}"
        VERBATIM)
    add_custom_target(winand_guest_unwinder DEPENDS "${guest_unwinder}")
    set(guest_unwinder_tls "${guest_unwinder}.winand-tls.bin")
    add_custom_command(OUTPUT "${guest_unwinder_tls}"
        COMMAND "$<TARGET_FILE:winand_native_prep>" aot-plan "${guest_unwinder}"
            --objdump "${WINAND_UNWIND_OBJDUMP}"
        DEPENDS "${guest_unwinder}" winand_native_prep
        COMMENT "Preparing packed AOT records for the guest unwinder"
        VERBATIM)
    add_custom_target(winand_guest_unwinder_aot DEPENDS "${guest_unwinder_tls}")
    add_dependencies(winand_art_bridge winand_guest_unwinder_aot)
    add_dependencies(winand_package_tools winand_guest_unwinder_aot)
    # App-bundle capture loads the ART bridge from winand_native_prep's own
    # (winandsys bin) directory, where the prepared guest unwinder is staged.
endif()

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang" AND CMAKE_SIZEOF_VOID_P EQUAL 8 AND
   CMAKE_SYSTEM_PROCESSOR MATCHES "^(AMD64|amd64|x86_64)$")
    get_filename_component(compiler_dir "${CMAKE_CXX_COMPILER}" DIRECTORY)
    find_program(WINAND_ELF_TEST_CLANG NAMES clang HINTS "${compiler_dir}")
    find_program(WINAND_ELF_TEST_LLD NAMES ld.lld HINTS "${compiler_dir}")
    if(WINAND_ELF_TEST_CLANG AND WINAND_ELF_TEST_LLD)
        set(elf_fixture "${CMAKE_CURRENT_BINARY_DIR}/elf_fixture.so")
        set(elf_stripped_code_ranges_fixture
            "${CMAKE_CURRENT_BINARY_DIR}/elf_stripped_code_ranges_fixture.so")
        set(elf_dependency "${CMAKE_CURRENT_BINARY_DIR}/elf_dependency.so")
        set(elf_process_fixture "${CMAKE_CURRENT_BINARY_DIR}/elf_process_fixture")
        set(guest_process_entry_fixture "${CMAKE_CURRENT_BINARY_DIR}/guest_process_entry_fixture")
        set(guest_process_worker_fixture "${CMAKE_CURRENT_BINARY_DIR}/guest_process_worker_fixture.so")
        add_custom_command(OUTPUT "${elf_dependency}"
            COMMAND "${WINAND_ELF_TEST_CLANG}" --target=x86_64-linux-gnu
                "--ld-path=${WINAND_ELF_TEST_LLD}" -ffreestanding -fno-stack-protector
                -fPIC -fasynchronous-unwind-tables -nostdlib -shared
                "-Wl,--hash-style=sysv,--eh-frame-hdr,-soname,elf_dependency.so"
                -o "${elf_dependency}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/elf_dependency.c"
            DEPENDS tests/elf_dependency.c VERBATIM)
        add_custom_command(OUTPUT "${elf_fixture}"
            COMMAND "${WINAND_ELF_TEST_CLANG}" --target=x86_64-linux-gnu
                "--ld-path=${WINAND_ELF_TEST_LLD}" -ffreestanding -fno-stack-protector
                -fasynchronous-unwind-tables -fPIC -fvisibility=hidden -nostdlib -shared
                "-Wl,--hash-style=gnu,--eh-frame-hdr,-z,separate-code,--pack-dyn-relocs=android"
                -o "${elf_fixture}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/elf_fixture.c" "${elf_dependency}"
            DEPENDS tests/elf_fixture.c "${elf_dependency}" VERBATIM)
        add_custom_target(winand_elf_fixture DEPENDS "${elf_fixture}")
        add_custom_command(OUTPUT "${elf_stripped_code_ranges_fixture}"
            COMMAND "${WINAND_ELF_TEST_CLANG}" --target=x86_64-linux-gnu
                "--ld-path=${WINAND_ELF_TEST_LLD}" -ffreestanding -fno-stack-protector
                -fasynchronous-unwind-tables -fPIC -fvisibility=hidden -nostdlib -shared
                "-Wl,--hash-style=sysv,--eh-frame-hdr,--strip-all,-z,separate-code"
                -o "${elf_stripped_code_ranges_fixture}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/elf_stripped_code_ranges_fixture.c"
            DEPENDS tests/elf_stripped_code_ranges_fixture.c VERBATIM)
        add_custom_target(winand_elf_stripped_code_ranges_fixture
            DEPENDS "${elf_stripped_code_ranges_fixture}")
        add_custom_command(OUTPUT "${elf_process_fixture}"
            COMMAND "${WINAND_ELF_TEST_CLANG}" --target=x86_64-linux-gnu
                "--ld-path=${WINAND_ELF_TEST_LLD}" -ffreestanding -fno-stack-protector
                -fPIC -fvisibility=hidden -nostdlib -pie
                "-Wl,--hash-style=sysv,-z,separate-code,-e,_start,--dynamic-linker=/system/bin/linker64"
                -o "${elf_process_fixture}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/guest_process_fixture.c"
            DEPENDS tests/guest_process_fixture.c VERBATIM)
        add_custom_target(winand_elf_process_fixture DEPENDS "${elf_process_fixture}")
        add_custom_command(OUTPUT "${guest_process_entry_fixture}"
            COMMAND "${WINAND_ELF_TEST_CLANG}" --target=x86_64-linux-gnu
                "--ld-path=${WINAND_ELF_TEST_LLD}" -ffreestanding -fno-stack-protector
                -fPIC -fvisibility=hidden -nostdlib -shared
                "-Wl,--hash-style=sysv,-z,separate-code,-e,_start"
                -o "${guest_process_entry_fixture}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/guest_process_entry_fixture.c"
            DEPENDS tests/guest_process_entry_fixture.c VERBATIM)
        add_custom_target(winand_guest_process_entry_fixture DEPENDS "${guest_process_entry_fixture}")
        add_custom_command(OUTPUT "${guest_process_worker_fixture}"
            COMMAND "${WINAND_ELF_TEST_CLANG}" --target=x86_64-linux-gnu
                "--ld-path=${WINAND_ELF_TEST_LLD}" -ffreestanding -fno-stack-protector
                -fPIC -fvisibility=hidden -nostdlib -shared
                "-Wl,--hash-style=sysv,-z,separate-code,-e,_start"
                -o "${guest_process_worker_fixture}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/guest_process_worker_fixture.c"
            DEPENDS tests/guest_process_worker_fixture.c VERBATIM)
        add_custom_target(winand_guest_process_worker_fixture
            DEPENDS "${guest_process_worker_fixture}")
        set(guest_process_worker_plan "${guest_process_worker_fixture}.winand-tls.bin")
        add_custom_command(OUTPUT "${guest_process_worker_plan}"
            COMMAND "$<TARGET_FILE:winand_native_prep>" aot-plan
                "${guest_process_worker_fixture}" --objdump "${WINAND_BUNDLED_OBJDUMP}"
            DEPENDS "${guest_process_worker_fixture}" winand_native_prep
                "${WINAND_BUNDLED_READOBJ}"
            VERBATIM)
        add_custom_target(winand_guest_process_worker_plan
            DEPENDS "${guest_process_worker_plan}")
        add_dependencies(winand_guest_process_start_tests winand_guest_process_entry_fixture)
        set(guest_process_entry_plan "${guest_process_entry_fixture}.winand-tls.bin")
        add_custom_command(OUTPUT "${guest_process_entry_plan}"
            COMMAND "$<TARGET_FILE:winand_native_prep>" aot-plan "${guest_process_entry_fixture}"
                --objdump "${WINAND_BUNDLED_OBJDUMP}"
            DEPENDS "${guest_process_entry_fixture}" winand_native_prep
                "${WINAND_BUNDLED_READOBJ}"
            VERBATIM)
        add_custom_target(winand_guest_process_entry_plan DEPENDS "${guest_process_entry_plan}")
        add_dependencies(winand_guest_process_start_tests winand_guest_process_entry_plan)
        add_test(NAME winand_runtime.guest_process_start
            COMMAND winand_guest_process_start_tests --execute
                "${guest_process_entry_fixture}" "${guest_process_entry_plan}")
        add_dependencies(winand_aot_worker winand_guest_process_entry_plan)
        if(WINAND_FETCH_AOSP_PREBUILTS)
            add_dependencies(winand_aot_worker winand_guest_process_worker_plan)
            add_test(NAME winand_runtime.aot_worker_smoke
                COMMAND "${CMAKE_COMMAND}"
                    "-DWORKER=$<TARGET_FILE:winand_aot_worker>"
                    "-DSYSTEM_ROOT=${CMAKE_BINARY_DIR}/winandsys/system"
                    "-DFIXTURE=${guest_process_worker_fixture}"
                    -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/aot_worker_smoke_test.cmake")
        endif()
        add_executable(winand_elf_tests tests/elf_tests.cpp tests/guest_fips_patch_tests.cpp
            tests/preparation_tests.cpp src/guest_fips.cpp)
        winand_apply_defaults(winand_elf_tests)
        target_link_libraries(winand_elf_tests PRIVATE winand_elf winand_common
            winand_guest_code_translator winand_guest_instruction_translation
            libbionic-win bcrypt)
        add_dependencies(winand_elf_tests winand_elf_fixture winand_elf_process_fixture
            winand_elf_stripped_code_ranges_fixture)
        add_test(NAME winand_runtime.elf_execution COMMAND winand_elf_tests "${elf_fixture}" "${elf_dependency}" "${elf_process_fixture}")
        add_test(NAME winand_runtime.elf_image_lifetime
            COMMAND winand_elf_tests --image-lifetime "${elf_dependency}")
        add_test(NAME winand_runtime.elf_stripped_code_ranges
            COMMAND winand_elf_tests --stripped-code-ranges
                "${elf_stripped_code_ranges_fixture}")
        add_test(NAME winand_runtime.framework_bundle_round_trip
            COMMAND winand_elf_tests --bundle-round-trip "${elf_fixture}" "${elf_dependency}")

        set(guest_abi_bridge_fixture "${CMAKE_CURRENT_BINARY_DIR}/guest_abi_bridge_fixture.so")
        add_custom_command(OUTPUT "${guest_abi_bridge_fixture}"
            COMMAND "${WINAND_ELF_TEST_CLANG}" --target=x86_64-linux-gnu
                "--ld-path=${WINAND_ELF_TEST_LLD}" -ffreestanding -fno-stack-protector
                -fPIC -fvisibility=hidden -nostdlib -shared
                "-Wl,--hash-style=sysv,-z,separate-code"
                -o "${guest_abi_bridge_fixture}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/guest_abi_bridge_fixture.c"
            DEPENDS tests/guest_abi_bridge_fixture.c VERBATIM)
        add_custom_target(winand_guest_abi_bridge_fixture DEPENDS "${guest_abi_bridge_fixture}")
        add_executable(winand_guest_abi_bridge_tests tests/guest_abi_bridge_tests.cpp)
        winand_apply_defaults(winand_guest_abi_bridge_tests)
        target_include_directories(winand_guest_abi_bridge_tests PRIVATE include "${PROJECT_SOURCE_DIR}/common/include")
        target_link_libraries(winand_guest_abi_bridge_tests PUBLIC winand_common PRIVATE winand_elf)
        add_dependencies(winand_guest_abi_bridge_tests winand_guest_abi_bridge_fixture)
        add_test(NAME winand_runtime.guest_abi_bridge
            COMMAND winand_guest_abi_bridge_tests "${guest_abi_bridge_fixture}")

        if(WINAND_ANGLE_PACKAGE_ROOT)
            foreach(angle_file IN ITEMS
                    "${WINAND_ANGLE_PACKAGE_ROOT}/bin/libEGL.dll"
                    "${WINAND_ANGLE_PACKAGE_ROOT}/bin/libGLESv2.dll"
                    "${WINAND_ANGLE_PACKAGE_ROOT}/bin/libz.dll"
                    "${WINAND_ANGLE_PACKAGE_ROOT}/debug/bin/libEGL.dll"
                    "${WINAND_ANGLE_PACKAGE_ROOT}/debug/bin/libGLESv2.dll"
                    "${WINAND_ANGLE_PACKAGE_ROOT}/debug/bin/libzd.dll")
                if(NOT EXISTS "${angle_file}")
                    message(FATAL_ERROR "WINAND_ANGLE_PACKAGE_ROOT is missing ${angle_file}")
                endif()
            endforeach()
            set(guest_angle_egl_fixture "${CMAKE_CURRENT_BINARY_DIR}/guest_angle_egl_fixture.so")
            add_custom_command(OUTPUT "${guest_angle_egl_fixture}"
                COMMAND "${WINAND_ELF_TEST_CLANG}" --target=x86_64-linux-gnu
                    "--ld-path=${WINAND_ELF_TEST_LLD}" -ffreestanding -fno-stack-protector
                    -fPIC -fvisibility=hidden -nostdlib -shared
                    "-Wl,--hash-style=sysv,-z,separate-code"
                    -o "${guest_angle_egl_fixture}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/guest_angle_egl_fixture.c"
                DEPENDS tests/guest_angle_egl_fixture.c VERBATIM)
            add_custom_target(winand_guest_angle_egl_fixture DEPENDS "${guest_angle_egl_fixture}")
            set(guest_angle_provider_fixture "${CMAKE_CURRENT_BINARY_DIR}/guest_angle_provider_fixture.so")
            add_custom_command(OUTPUT "${guest_angle_provider_fixture}"
                COMMAND "${WINAND_ELF_TEST_CLANG}" --target=x86_64-linux-gnu
                    "--ld-path=${WINAND_ELF_TEST_LLD}" -ffreestanding -fno-stack-protector
                    -fPIC -fvisibility=hidden -nostdlib -shared
                    "-Wl,--hash-style=sysv,-z,separate-code"
                    -o "${guest_angle_provider_fixture}"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/guest_angle_provider_fixture.c"
                DEPENDS tests/guest_angle_provider_fixture.c VERBATIM)
            add_custom_target(winand_guest_angle_provider_fixture DEPENDS "${guest_angle_provider_fixture}")
            target_sources(winand_engine_fixture PRIVATE src/angle_egl_bridge.cpp)
            target_include_directories(winand_engine_fixture PRIVATE src
                "${PROJECT_SOURCE_DIR}/winandsys/libbionic-win/include"
                "${WINAND_ANGLE_PACKAGE_ROOT}/include" "${CMAKE_CURRENT_BINARY_DIR}")
            target_compile_definitions(winand_engine_fixture PRIVATE
                WINAND_TEST_ANGLE WINAND_ANGLE_HWUI)
            target_link_libraries(winand_engine_fixture PRIVATE libbionic-win winand_elf)
            add_dependencies(winand_engine_fixture winand_guest_angle_egl_fixture)
            add_test(NAME winand_runtime.guest_angle_window
                COMMAND winand_framework_tests --direct "$<TARGET_FILE_DIR:winand_engine_fixture>"
                    "${guest_angle_egl_fixture}"
                    "$<IF:$<CONFIG:Debug>,${WINAND_ANGLE_PACKAGE_ROOT}/debug/bin,${WINAND_ANGLE_PACKAGE_ROOT}/bin>")
            set_tests_properties(winand_runtime.guest_angle_window PROPERTIES TIMEOUT 20)
            add_executable(winand_guest_angle_egl_tests tests/guest_angle_egl_tests.cpp
                src/angle_egl_bridge.cpp)
            winand_apply_defaults(winand_guest_angle_egl_tests)
            target_include_directories(winand_guest_angle_egl_tests PRIVATE include src
                "${PROJECT_SOURCE_DIR}/common/include"
                "${PROJECT_SOURCE_DIR}/winandsys/libbionic-win/include"
                "${WINAND_ANGLE_PACKAGE_ROOT}/include"
                "${CMAKE_CURRENT_BINARY_DIR}")
            target_compile_definitions(winand_guest_angle_egl_tests PRIVATE WINAND_ANGLE_HWUI)
            target_link_libraries(winand_guest_angle_egl_tests PUBLIC winand_common PRIVATE winand_elf libbionic-win d3d11 dcomp)
            add_dependencies(winand_guest_angle_egl_tests winand_guest_angle_egl_fixture
                winand_guest_angle_provider_fixture)
            add_test(NAME winand_runtime.guest_angle_egl
                COMMAND winand_guest_angle_egl_tests "${guest_angle_egl_fixture}"
                    "${guest_angle_provider_fixture}"
                    "$<IF:$<CONFIG:Debug>,${WINAND_ANGLE_PACKAGE_ROOT}/debug/bin,${WINAND_ANGLE_PACKAGE_ROOT}/bin>")
            set_tests_properties(winand_runtime.guest_angle_egl PROPERTIES TIMEOUT 30)
        endif()

        find_program(WINAND_FS_OBJDUMP NAMES llvm-objdump HINTS "${compiler_dir}")
        if(WINAND_FS_OBJDUMP)
            add_dependencies(winand_elf_tests winand winand_native_prep)
            add_test(NAME winand_runtime.native_preparation
                COMMAND winand_elf_tests --preparation "$<TARGET_FILE:winand_native_prep>"
                    "${WINAND_ELF_TEST_CLANG}" "${WINAND_ELF_TEST_LLD}" "${WINAND_FS_OBJDUMP}")
        endif()
        set(WINAND_TEST_ANDROID_LIBCXX "" CACHE FILEPATH "Staged Android libc++.so for guest C++ unwind tests")
        if(WINAND_ANDROID_UNWIND_ARCHIVE AND WINAND_TEST_ANDROID_LIBCXX)
            set(unwind_fixture "${CMAKE_CURRENT_BINARY_DIR}/elf_unwind_fixture.so")
            add_custom_command(OUTPUT "${unwind_fixture}"
                COMMAND "${WINAND_ELF_TEST_CLANG}" --target=x86_64-linux-android
                    "--ld-path=${WINAND_ELF_TEST_LLD}" -fPIC -fexceptions -fno-stack-protector
                    -nostdlib -shared "-Wl,--hash-style=both,--eh-frame-hdr,-z,separate-code"
                    -o "${unwind_fixture}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/elf_unwind_fixture.cpp"
                    "${WINAND_TEST_ANDROID_LIBCXX}"
                DEPENDS tests/elf_unwind_fixture.cpp "${WINAND_TEST_ANDROID_LIBCXX}" VERBATIM)
            add_custom_target(winand_elf_unwind_fixture DEPENDS "${unwind_fixture}")
            add_dependencies(winand_elf_tests winand_elf_unwind_fixture winand_guest_unwinder)
            add_test(NAME winand_runtime.elf_cpp_unwind COMMAND winand_elf_tests "${elf_fixture}" "${elf_dependency}"
                "${elf_process_fixture}" "${unwind_fixture}" "${WINAND_TEST_ANDROID_LIBCXX}" "${guest_unwinder}")
            set_tests_properties(winand_runtime.elf_cpp_unwind PROPERTIES TIMEOUT 30)
        endif()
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
