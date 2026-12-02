set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/bin")
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/bin")

add_subdirectory(winandsys)
add_subdirectory(libbionic-win)
add_subdirectory(winand_framework)
add_subdirectory(winand_runtime)

option(WINAND_FETCH_AOSP_PREBUILTS "Stage a locally supplied x86-64 AOSP system image" OFF)
if(WINAND_FETCH_AOSP_PREBUILTS)
    include(cmake/FetchAospPrebuilts.cmake)
    add_dependencies(winand_runtime aosp_prebuilts)
endif()

set(WINAND_GS_ELF "" CACHE FILEPATH "x86-64 ELF to analyze for guest GS translation")
if(WINAND_GS_ELF)
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    find_program(WINAND_GS_OBJDUMP NAMES llvm-objdump REQUIRED)
    add_custom_target(winand_guest_gs_plan
        COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/winand_runtime/tools/plan_guest_gs.py"
            "${WINAND_GS_ELF}"
            --cache "${CMAKE_CURRENT_BINARY_DIR}/translated"
            --objdump "${WINAND_GS_OBJDUMP}"
        VERBATIM)
    add_dependencies(winand_art_bridge winand_guest_gs_plan)
    add_test(NAME winand_runtime.guest_gs_plan
        COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/winand_runtime/tests/guest_gs_plan_tests.py"
            "${CMAKE_CURRENT_SOURCE_DIR}/winand_runtime/tools/plan_guest_gs.py")
endif()

# Prepare offline, not while starting ART. Existing GS/syscall plans are kept.
find_package(Python3 QUIET COMPONENTS Interpreter)
if(Python3_Interpreter_FOUND)
    add_test(NAME winand_runtime.guest_fs_plan
        COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/winand_runtime/tests/guest_fs_plan_tests.py")
    add_test(NAME winand_runtime.guest_syscall_image
        COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/winand_runtime/tests/guest_syscall_image_tests.py")
    add_test(NAME winand_runtime.guest_tls_templates
        COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/winand_runtime/tests/guest_tls_template_tests.py")
    get_filename_component(compiler_dir "${CMAKE_CXX_COMPILER}" DIRECTORY)
    find_program(WINAND_FS_OBJDUMP NAMES llvm-objdump HINTS "${compiler_dir}"
        "${CMAKE_BINARY_DIR}/devtools/bin/llvm/bin")
    if(WINAND_FS_OBJDUMP)
        set(fs_roots "${CMAKE_CURRENT_BINARY_DIR}/system")
        if(WINAND_FETCH_AOSP_PREBUILTS OR TARGET winand_guest_unwinder OR
           IS_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/bin/android")
            list(APPEND fs_roots "${CMAKE_CURRENT_BINARY_DIR}/bin/android")
        endif()
        add_custom_target(winand_guest_fs_plans
            COMMAND "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/winand_runtime/tools/plan_guest_fs.py"
                ${fs_roots} --objdump "${WINAND_FS_OBJDUMP}"
            USES_TERMINAL
            VERBATIM)
        add_custom_target(winand_guest_syscall_images
            COMMAND "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/winand_runtime/tools/prepare_guest_syscalls.py"
                ${fs_roots} --objdump "${WINAND_FS_OBJDUMP}"
            USES_TERMINAL
            VERBATIM)
        add_custom_target(winand_guest_tls_templates
            COMMAND "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/winand_runtime/tools/prepare_guest_tls.py"
                ${fs_roots}
            USES_TERMINAL
            VERBATIM)
        add_dependencies(winand_guest_tls_templates winand_guest_fs_plans)
        if(TARGET aosp_prebuilts)
            add_dependencies(winand_guest_fs_plans aosp_prebuilts)
            add_dependencies(winand_guest_syscall_images aosp_prebuilts)
        endif()
        if(TARGET winand_guest_unwinder)
            add_dependencies(winand_guest_fs_plans winand_guest_unwinder)
            add_dependencies(winand_guest_syscall_images winand_guest_unwinder)
        endif()
    endif()
endif()
