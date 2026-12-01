function(winand_apply_defaults target_name)
    target_compile_definitions(${target_name} PRIVATE
        UNICODE
        _UNICODE
        WIN32_LEAN_AND_MEAN
        NOMINMAX
    )

    if(MSVC)
        target_compile_options(${target_name} PRIVATE /W4 /utf-8 /Gw /Gy)
        # Emit CodeView information into every object used by debug builds.
        # A PDB left by an earlier build is not proof that the current PE
        # references it. Force the full linker PDB and its RSDS record.
        target_compile_options(${target_name} PRIVATE
            "$<$<CONFIG:Debug,RelWithDebInfo>:/Zi>")
        get_target_property(target_type ${target_name} TYPE)
        if(target_type STREQUAL "EXECUTABLE" OR target_type STREQUAL "SHARED_LIBRARY"
           OR target_type STREQUAL "MODULE_LIBRARY")
            target_link_options(${target_name} PRIVATE
                "$<$<CONFIG:Debug,RelWithDebInfo>:/DEBUG:FULL>"
                "$<$<CONFIG:Debug,RelWithDebInfo>:/INCREMENTAL:NO>")
        endif()
        # Identical COMDAT folding can assign the same instruction address to
        # functions with different PDB line tables. Keep source identity when
        # building configurations intended for debugging.
        target_link_options(${target_name} PRIVATE
            "$<$<CONFIG:Debug>:/OPT:NOREF>"
            "$<$<NOT:$<CONFIG:Debug>>:/OPT:REF>"
            "$<IF:$<CONFIG:Debug,RelWithDebInfo>,/OPT:NOICF,/OPT:ICF>")
    endif()
endfunction()
