function(winand_nuget_package output id version marker)
    set(package "${CMAKE_CURRENT_BINARY_DIR}/packages/${id}")
    if(NOT EXISTS "${package}/${marker}")
        set(archive "${package}/${id}.${version}.nupkg")
        file(MAKE_DIRECTORY "${package}")
        file(DOWNLOAD "https://api.nuget.org/v3-flatcontainer/${id}/${version}/${id}.${version}.nupkg"
            "${archive}" TLS_VERIFY ON STATUS result)
        list(GET result 0 error)
        if(error)
            message(FATAL_ERROR "Could not restore ${id} ${version}: ${result}")
        endif()
        file(ARCHIVE_EXTRACT INPUT "${archive}" DESTINATION "${package}")
        file(REMOVE "${archive}")
    endif()
    set(${output} "${package}" PARENT_SCOPE)
endfunction()

winand_nuget_package(projection microsoft.windows.cppwinrt 2.0.250303.1 bin/cppwinrt.exe)
winand_nuget_package(foundation microsoft.windowsappsdk.foundation 1.8.260803002 include/MddBootstrap.h)
winand_nuget_package(interactive microsoft.windowsappsdk.interactiveexperiences 1.8.260708001 include/winrt/Microsoft.UI.Interop.h)
winand_nuget_package(winui microsoft.windowsappsdk.winui 1.8.260803003 metadata/Microsoft.UI.Xaml.winmd)

winand_nuget_package(webview microsoft.web.webview2 1.0.3179.45 lib/Microsoft.Web.WebView2.Core.winmd)

file(TO_CMAKE_PATH "$ENV{WindowsSdkDir}" sdk_dir)
if(NOT sdk_dir)
    cmake_host_system_information(RESULT sdk_dir QUERY WINDOWS_REGISTRY
        "HKLM/SOFTWARE/Microsoft/Windows Kits/Installed Roots" VALUE KitsRoot10 VIEW BOTH)
endif()
file(GLOB system_metadata "${sdk_dir}/UnionMetadata/10.*/Windows.winmd")
list(SORT system_metadata COMPARE NATURAL ORDER DESCENDING)
if(NOT system_metadata)
    message(FATAL_ERROR "Windows SDK WinRT metadata is required. Configure from an x64 Visual Studio Developer Command Prompt.")
endif()
list(GET system_metadata 0 system_winmd)
file(GLOB interactive_metadata "${interactive}/metadata/10.0.18362.0/*.winmd")
file(GLOB foundation_metadata "${foundation}/metadata/*.winmd")
set(metadata "${webview}/lib/Microsoft.Web.WebView2.Core.winmd" ${foundation_metadata} "${system_winmd}" ${interactive_metadata}
    "${winui}/metadata/Microsoft.UI.Text.winmd" "${winui}/metadata/Microsoft.UI.Xaml.winmd")

set(projection_dir "${CMAKE_CURRENT_BINARY_DIR}/projection")
set(projection_stamp "${projection_dir}/projection.stamp")
get_filename_component(sdk_version_dir "${system_winmd}" DIRECTORY)
get_filename_component(sdk_version "${sdk_version_dir}" NAME)
find_program(devtools_midl midl.exe HINTS "${sdk_dir}/bin/${sdk_version}/x64" REQUIRED)
set(view_idl "${CMAKE_CURRENT_SOURCE_DIR}/src/view/WorkbenchView.idl")
set(view_winmd "${CMAKE_CURRENT_BINARY_DIR}/WinAnd.DevTools.winmd")
set(midl_references)
foreach(reference IN LISTS metadata)
    cmake_path(NATIVE_PATH reference native_reference)
    list(APPEND midl_references /reference "${native_reference}")
endforeach()
cmake_path(NATIVE_PATH sdk_version_dir native_metadata_dir)
cmake_path(NATIVE_PATH view_idl native_idl)
cmake_path(NATIVE_PATH view_winmd native_winmd)
add_custom_command(OUTPUT "${view_winmd}"
    COMMAND "${devtools_midl}" /nologo /winrt /nomidl /h nul /metadata_dir "${native_metadata_dir}" /winmd "${native_winmd}"
        ${midl_references} "${native_idl}"
    DEPENDS "${view_idl}" ${metadata}
    COMMENT "Compiling DevTools view IDL"
    VERBATIM)
add_custom_command(OUTPUT "${projection_stamp}"
    COMMAND "${projection}/bin/cppwinrt.exe" -input ${metadata} -output "${projection_dir}"
    COMMAND "${projection}/bin/cppwinrt.exe" -input "${view_winmd}" -reference ${metadata} -output "${projection_dir}" -component
    COMMAND "${CMAKE_COMMAND}" -E touch "${projection_stamp}"
    DEPENDS "${view_winmd}" ${metadata} "${projection}/bin/cppwinrt.exe"
    COMMENT "Generating C++/WinRT projections for DevTools"
    VERBATIM)
add_custom_target(winand_devtools_projection DEPENDS "${projection_stamp}")
add_dependencies(winand_devtools winand_devtools_projection)
target_include_directories(winand_devtools SYSTEM PRIVATE "${projection_dir}" "${foundation}/include" "${interactive}/include" "${winui}/include")
target_link_libraries(winand_devtools PRIVATE runtimeobject
    "${foundation}/lib/native/x64/Microsoft.WindowsAppRuntime.Bootstrap.lib")
add_custom_command(TARGET winand_devtools POST_BUILD
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different
        "${foundation}/runtimes/win-x64/native/Microsoft.WindowsAppRuntime.Bootstrap.dll"
        "$<TARGET_FILE_DIR:winand_devtools>"
    VERBATIM)

set(workbench_markup "${CMAKE_CURRENT_SOURCE_DIR}/src/view/WorkbenchView.xaml")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${workbench_markup}")
file(READ "${workbench_markup}" workbench_xaml)
configure_file(src/view/WorkbenchMarkup.h.in "${projection_dir}/WorkbenchMarkup.h" @ONLY)
