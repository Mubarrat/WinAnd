#pragma once

#include <Windows.h>
#include <cstdint>

extern "C" __declspec(dllimport) int WINAPI WinAndRunGuestElfProcessV1(
    const wchar_t* system_root, const wchar_t* executable_path,
    std::uint32_t argument_count, const wchar_t* const* arguments,
    std::uint32_t environment_count, const wchar_t* const* environment,
    wchar_t* error, std::uint32_t error_capacity);

extern "C" __declspec(dllimport) int WINAPI WinAndCaptureBundleV1(
    const wchar_t* system_root,
    const wchar_t* framework_output,
    const wchar_t* app_output,
    std::uint32_t app_lib_count, const wchar_t* const* app_lib_paths,
    wchar_t* error, std::uint32_t error_capacity);
