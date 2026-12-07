#pragma once

#include <cstdint>
#include <map>
#include <span>
#include <string>
#include <vector>

namespace winand::cli {

struct AndroidVectorPath {
    std::wstring data;
    std::wstring fill;
    std::wstring opacity;
    bool even_odd = false;
};

struct AndroidManifest {
    std::wstring label;
    std::wstring package;
    std::wstring launcher_activity;
    std::wstring application_class;
    std::vector<std::wstring> startup_initializers;
    std::uint32_t application_theme = 0;
    std::uint32_t activity_theme = 0;
    std::uint32_t target_sdk_version = 0;
    std::wstring version_name;
    std::uint32_t version_code = 0;
    std::wstring publisher;
    std::wstring icon;
    std::wstring round_icon;
    std::wstring icon_id;
    std::wstring round_icon_id;
    std::wstring foreground;
    std::wstring background;
    std::wstring viewport_width;
    std::wstring viewport_height;
    std::vector<AndroidVectorPath> paths;
    bool unsupported_vector = false;
    std::vector<std::wstring> extensions;
};

AndroidManifest ReadAndroidManifest(std::span<const char> bytes, bool protobuf,
                                   const std::map<std::uint32_t, std::wstring>& resources);
std::map<std::uint32_t, std::wstring> ReadAndroidProtoResources(std::span<const char> bytes);
std::map<std::uint32_t, std::wstring> ReadAndroidResources(std::span<const char> bytes);

} // namespace winand::cli
