include(FetchContent)

set(FETCHCONTENT_BASE_DIR "${CMAKE_CURRENT_BINARY_DIR}/_deps")
set(WINAND_AOSP_DOWNLOAD_CACHE "${CMAKE_CURRENT_BINARY_DIR}/aosp-downloads"
    CACHE PATH "Directory containing cached Android SDK and image tool archives")
function(winand_aosp_source url out)
    get_filename_component(filename "${url}" NAME)
    if(WINAND_AOSP_DOWNLOAD_CACHE AND EXISTS "${WINAND_AOSP_DOWNLOAD_CACHE}/${filename}")
        set("${out}" "${WINAND_AOSP_DOWNLOAD_CACHE}/${filename}" PARENT_SCOPE)
    else()
        set("${out}" "${url}" PARENT_SCOPE)
    endif()
endfunction()

winand_aosp_source("https://dl.google.com/android/repository/sys-img/google_apis/x86_64-37.0_r08.zip" sdk_source)
winand_aosp_source("https://github.com/sekaiacg/erofs-tools/releases/download/v1.9.4-261112/erofs-tools-v1.9.4-gf36cadb5-261112-Cygwin_x86_64.zip" erofs_source)

# Google SDK system-images;android-37.0;google_apis;x86_64, revision 8.
# The checksum is published in Google's SDK repository XML.
FetchContent_Declare(aosp_sysimg
    URL "${sdk_source}"
    URL_HASH SHA1=a266cfbcf4d6c769b166c0af4d68eff0e4f4a5e3
    TLS_VERIFY TRUE
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    SOURCE_SUBDIR _winand_no_cmake_project
)

FetchContent_Declare(aosp_erofs_tools
    URL "${erofs_source}"
    URL_HASH SHA256=6df4e2c29a1ad1dc681c4bb02c0f4ae3986a5090638b5e2ad246fbf59c272504
    TLS_VERIFY TRUE
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    SOURCE_SUBDIR _winand_no_cmake_project
)

# These files are opened as archives or used as portable tools. No installer runs.
function(winand_aosp_download url filename sha256)
    winand_aosp_source("${url}" source)
    if(IS_ABSOLUTE "${source}")
        file(SHA256 "${source}" hash)
        if(NOT hash STREQUAL sha256)
            message(FATAL_ERROR "Unexpected checksum for ${source}")
        endif()
        file(COPY_FILE "${source}" "${filename}" ONLY_IF_DIFFERENT)
        return()
    endif()
    file(DOWNLOAD "${source}" "${filename}"
        EXPECTED_HASH "SHA256=${sha256}"
        TLS_VERIFY ON
        STATUS status
    )
    list(GET status 0 code)
    if(NOT code EQUAL 0)
        list(GET status 1 reason)
        message(FATAL_ERROR "Could not fetch an Android image tool: ${reason}")
    endif()
endfunction()

FetchContent_MakeAvailable(aosp_erofs_tools)
set(aosp_tools "${CMAKE_CURRENT_BINARY_DIR}/aosp-tools")
file(MAKE_DIRECTORY "${aosp_tools}")
winand_aosp_download("https://github.com/ip7z/7zip/releases/download/26.06/7zr.exe"
    "${aosp_tools}/7zr.exe" e80db2dad715a6c5adabe292d31ed54e11f4e9b99ca349827b50573b175891bc)
winand_aosp_download("https://github.com/ip7z/7zip/releases/download/26.06/7z2606-x64.exe"
    "${aosp_tools}/7z2606-x64.exe" 9b697f65ecc2d9b0152f5ee96d72dde522a7827690349d9307935dacf40f42ec)
FetchContent_MakeAvailable(aosp_sysimg)

# FetchContent may strip a single common archive directory.
set(aosp_image "${aosp_sysimg_SOURCE_DIR}/x86_64/system.img")
if(NOT EXISTS "${aosp_image}")
    set(aosp_image "${aosp_sysimg_SOURCE_DIR}/system.img")
endif()
if(NOT EXISTS "${aosp_image}")
    message(FATAL_ERROR "The Android SDK archive does not contain system.img")
endif()
get_filename_component(aosp_image_dir "${aosp_image}" DIRECTORY)

add_executable(winand_unpack_system "${CMAKE_CURRENT_LIST_DIR}/../tools/unpack_system.cpp")
winand_apply_defaults(winand_unpack_system)
target_link_libraries(winand_unpack_system PRIVATE winand_common)

set(aosp_stage "${CMAKE_CURRENT_BINARY_DIR}/system")
set(aosp_stamp "${aosp_stage}/.winand-aosp-prebuilts")
set(aosp_script "${CMAKE_CURRENT_LIST_DIR}/StageAospPrebuilts.cmake")
add_custom_command(
    OUTPUT "${aosp_stamp}"
    BYPRODUCTS "${aosp_stage}/framework/framework.jar"
    COMMAND "${CMAKE_COMMAND}"
        "-DIMAGE=${aosp_image}"
        "-DUNPACK_SYSTEM=$<TARGET_FILE:winand_unpack_system>"
        "-DSDK_NOTICE=${aosp_image_dir}/NOTICE.txt"
        "-DOUTPUT=${aosp_stage}"
        "-DEROFS=${aosp_erofs_tools_SOURCE_DIR}/fsck.erofs.exe"
        "-DSEVEN_ZR=${aosp_tools}/7zr.exe"
        "-DSEVEN_Z_INSTALLER=${aosp_tools}/7z2606-x64.exe"
        -P "${aosp_script}"
    DEPENDS winand_unpack_system "${aosp_image}" "${aosp_script}"
        "${aosp_erofs_tools_SOURCE_DIR}/fsck.erofs.exe" "${aosp_tools}/7zr.exe" "${aosp_tools}/7z2606-x64.exe"
    COMMENT "Staging Android 17 x86-64 framework libraries and ART APEX"
    VERBATIM
)
set(aosp_bin "${CMAKE_CURRENT_BINARY_DIR}/bin/android")
set(aosp_bin_files "")
set(aosp_sources "")
foreach(name IN ITEMS libart libartbase libartpalette libdexfile libjavacore libopenjdk libopenjdkjvm
                      libnativehelper libnativeloader libsigchain libc++ liblz4 liblzma)
    list(APPEND aosp_sources "apex/com.android.art/lib64/${name}.so")
endforeach()
foreach(name IN ITEMS libandroidfw libhwui libsqlite libz libcrypto libssl libnativewindow libbinder liblog libbase)
    list(APPEND aosp_sources "lib64/${name}.so")
endforeach()
foreach(path IN LISTS aosp_sources)
    get_filename_component(filename "${path}" NAME)
    set(destination "${aosp_bin}/${filename}")
    if(destination IN_LIST aosp_bin_files)
        message(FATAL_ERROR "Duplicate staged Android library filename: ${filename}")
    endif()
    list(APPEND aosp_bin_files "${destination}")
    add_custom_command(OUTPUT "${destination}"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${aosp_bin}"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${aosp_stage}/${path}" "${destination}"
        DEPENDS "${aosp_stamp}" "${CMAKE_CURRENT_LIST_FILE}"
        VERBATIM)
endforeach()
add_custom_target(aosp_prebuilts ALL DEPENDS "${aosp_stamp}" ${aosp_bin_files})
