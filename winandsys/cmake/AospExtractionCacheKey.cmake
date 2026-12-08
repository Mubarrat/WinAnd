cmake_minimum_required(VERSION 3.24)

function(winand_compute_aosp_extraction_cache_keys prefix)
    cmake_parse_arguments(PARSE_ARGV 1 ARG ""
        "IMAGE_SHA256;CLEANUP_SOURCE;UNPACK_SOURCE;PACKAGE_SOURCE;PACKAGE_HEADER;UNPACK_BINARY;EROFS;SEVEN_ZR;SEVEN_Z_INSTALLER;IMAGE_NOTICES"
        "")
    foreach(required IN ITEMS IMAGE_SHA256 CLEANUP_SOURCE UNPACK_SOURCE PACKAGE_SOURCE
            PACKAGE_HEADER UNPACK_BINARY EROFS SEVEN_ZR SEVEN_Z_INSTALLER)
        if(NOT ARG_${required})
            message(FATAL_ERROR "AOSP extraction cache key requires ${required}")
        endif()
    endforeach()

    foreach(input IN ITEMS "${ARG_CLEANUP_SOURCE}" "${ARG_UNPACK_SOURCE}"
            "${ARG_PACKAGE_SOURCE}" "${ARG_PACKAGE_HEADER}" "${ARG_EROFS}"
            "${ARG_SEVEN_ZR}" "${ARG_SEVEN_Z_INSTALLER}")
        if(NOT EXISTS "${input}")
            message(FATAL_ERROR "AOSP extraction cache input is missing: ${input}")
        endif()
    endforeach()
    if(ARG_IMAGE_NOTICES AND NOT EXISTS "${ARG_IMAGE_NOTICES}")
        message(FATAL_ERROR "AOSP image notices file is missing: ${ARG_IMAGE_NOTICES}")
    endif()
    if(NOT EXISTS "${ARG_UNPACK_BINARY}")
        message(FATAL_ERROR "AOSP unpacker executable is missing: ${ARG_UNPACK_BINARY}")
    endif()

    file(SHA256 "${ARG_CLEANUP_SOURCE}" cleanup_hash)
    # Bump this version when extraction rules or staged input-tree policy change.
    set(extraction_identity "6\n${ARG_IMAGE_SHA256}\n${cleanup_hash}")
    foreach(input IN ITEMS "${ARG_UNPACK_SOURCE}" "${ARG_PACKAGE_SOURCE}" "${ARG_PACKAGE_HEADER}")
        file(SHA256 "${input}" input_hash)
        string(APPEND extraction_identity "\n${input}\n${input_hash}")
    endforeach()
    foreach(input IN ITEMS "${ARG_EROFS}" "${ARG_SEVEN_ZR}" "${ARG_SEVEN_Z_INSTALLER}"
            "${ARG_IMAGE_NOTICES}")
        if(input)
            file(SHA256 "${input}" input_hash)
            string(APPEND extraction_identity "\n${input}\n${input_hash}")
        endif()
    endforeach()
    string(SHA256 extraction_key "${extraction_identity}")

    # Version 4 also hashed the linked unpacker binary. Accept it once so the
    # extracted tree produced by that implementation can migrate without work.
    set(legacy_identity "4\n${ARG_IMAGE_SHA256}\n${cleanup_hash}")
    foreach(input IN ITEMS "${ARG_UNPACK_BINARY}" "${ARG_EROFS}" "${ARG_SEVEN_ZR}"
            "${ARG_SEVEN_Z_INSTALLER}" "${ARG_IMAGE_NOTICES}")
        if(input)
            file(SHA256 "${input}" input_hash)
            string(APPEND legacy_identity "\n${input}\n${input_hash}")
        endif()
    endforeach()
    string(SHA256 legacy_key "${legacy_identity}")

    set(${prefix}_CURRENT "${extraction_key}" PARENT_SCOPE)
    set(${prefix}_LEGACY "${legacy_key}" PARENT_SCOPE)
endfunction()
