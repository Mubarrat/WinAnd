function(winand_apply_defaults target_name)
    target_compile_definitions(${target_name} PRIVATE
        UNICODE
        _UNICODE
        WIN32_LEAN_AND_MEAN
        NOMINMAX
    )

    if(MSVC)
        target_compile_options(${target_name} PRIVATE /W4 /utf-8 /Gw /Gy)
        target_link_options(${target_name} PRIVATE /OPT:REF /OPT:ICF)
    endif()
endfunction()
