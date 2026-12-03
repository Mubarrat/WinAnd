file(COPY_FILE "${SOURCE}" "${DESTINATION}" ONLY_IF_DIFFERENT)
foreach(suffix IN ITEMS .winand-gs.json .winand-fs.json
                        .winand-syscalls.json .winand-syscalls.elf .winand-tls.json .winand-fips.json .winand-tls.bin)
    if(EXISTS "${SOURCE}${suffix}")
        file(COPY_FILE "${SOURCE}${suffix}" "${DESTINATION}${suffix}" ONLY_IF_DIFFERENT)
    else()
        file(REMOVE "${DESTINATION}${suffix}")
    endif()
endforeach()
