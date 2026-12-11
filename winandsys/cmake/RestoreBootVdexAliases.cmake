function(restore_boot_vdex_aliases destination)
    # Android images use links such as framework/x86_64/boot.vdex ->
    # ../boot.vdex. EROFS extraction omits symlinks, leaving ART unable to
    # validate the matching boot image and forcing imageless startup.
    file(GLOB_RECURSE boot_vdex LIST_DIRECTORIES FALSE "${destination}/boot*.vdex")
    foreach(target IN LISTS boot_vdex)
        get_filename_component(directory "${target}" DIRECTORY)
        get_filename_component(directory_name "${directory}" NAME)
        if(directory_name STREQUAL "x86_64" OR NOT IS_DIRECTORY "${directory}/x86_64")
            continue()
        endif()
        get_filename_component(name "${target}" NAME)
        set(alias "${directory}/x86_64/${name}")
        if(NOT EXISTS "${alias}" AND EXISTS "${target}")
            file(COPY_FILE "${target}" "${alias}")
            message(STATUS "Restored Android boot VDEX alias: ${alias}")
        endif()
    endforeach()
endfunction()
