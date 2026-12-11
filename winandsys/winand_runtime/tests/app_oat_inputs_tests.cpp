#include "app_oat_inputs.h"

#include <Windows.h>

#include <iostream>
#include <fstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {

void Require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

void U16(std::vector<char>& bytes, std::uint16_t value) {
    bytes.push_back(static_cast<char>(value));
    bytes.push_back(static_cast<char>(value >> 8));
}

void U32(std::vector<char>& bytes, std::uint32_t value) {
    U16(bytes, static_cast<std::uint16_t>(value));
    U16(bytes, static_cast<std::uint16_t>(value >> 16));
}

std::vector<char> Zip(std::initializer_list<std::string_view> names) {
    std::vector<char> output;
    std::vector<std::uint32_t> offsets;
    for (const auto name : names) {
        offsets.push_back(static_cast<std::uint32_t>(output.size()));
        U32(output, 0x04034b50);
        U16(output, 20); U16(output, 0); U16(output, 0); U16(output, 0);
        U16(output, 0); U32(output, 0); U32(output, 0); U32(output, 0);
        U16(output, static_cast<std::uint16_t>(name.size())); U16(output, 0);
        output.insert(output.end(), name.begin(), name.end());
    }
    const auto directory_start = static_cast<std::uint32_t>(output.size());
    std::size_t index = 0;
    for (const auto name : names) {
        U32(output, 0x02014b50);
        U16(output, 20); U16(output, 20); U16(output, 0); U16(output, 0);
        U16(output, 0); U16(output, 0); U32(output, 0); U32(output, 0);
        U32(output, 0); U16(output, static_cast<std::uint16_t>(name.size()));
        U16(output, 0); U16(output, 0); U16(output, 0); U16(output, 0);
        U32(output, 0); U32(output, offsets[index++]);
        output.insert(output.end(), name.begin(), name.end());
    }
    const auto directory_size = static_cast<std::uint32_t>(output.size()) - directory_start;
    U32(output, 0x06054b50);
    U16(output, 0); U16(output, 0);
    U16(output, static_cast<std::uint16_t>(names.size()));
    U16(output, static_cast<std::uint16_t>(names.size()));
    U32(output, directory_size); U32(output, directory_start); U16(output, 0);
    return output;
}

void DetectsOnlyRootDexFiles() {
    const auto code_apk = Zip({"AndroidManifest.xml", "classes.dex", "classes2.dex"});
    const auto resource_apk = Zip({"AndroidManifest.xml", "res/layout/main.xml", "assets/classes.dex"});
    Require(winand::runtime::ApkContainsDex(code_apk), "Root dex files were not detected");
    Require(!winand::runtime::ApkContainsDex(resource_apk),
        "A nested asset named classes.dex was treated as executable code");

    const auto path = std::filesystem::temp_directory_path() /
        (L"winand-app-oat-input-test-" + std::to_wstring(GetCurrentProcessId()) + L".apk");
    {
        std::ofstream file(path, std::ios::binary | std::ios::trunc);
        file.write(code_apk.data(), static_cast<std::streamsize>(code_apk.size()));
        Require(static_cast<bool>(file), "Could not write APK file-inspection fixture");
    }
    Require(winand::runtime::ApkFileContainsDex(path),
        "File-based inspection did not find DEX in the central directory");
    std::filesystem::remove(path);

    auto corrupt = code_apk;
    corrupt.back() = 1;
    bool rejected = false;
    try { (void)winand::runtime::ApkContainsDex(corrupt); }
    catch (const std::exception&) { rejected = true; }
    Require(rejected, "An APK with a malformed ZIP end record was accepted");
}

void BuildsOrderedSplitDexInputsAndContext() {
    const std::vector<winand::runtime::AppOatDexInput> inputs{
        {L"/data/app/base.apk", true},
        {L"/data/app/resources.apk", false},
        {L"/data/app/feature.apk", true}};
    const auto result = winand::runtime::BuildAppOatCompilerInputs(inputs);
    Require(result.class_loader_context == L"PCL[/data/app/base.apk:/data/app/feature.apk]",
        "The class-loader context did not preserve ordered code-bearing APKs");
    Require(result.arguments.size() == 4 &&
            result.arguments[0] == L"--dex-file=/data/app/base.apk" &&
            result.arguments[1] == L"--dex-location=/data/app/base.apk" &&
            result.arguments[2] == L"--dex-file=/data/app/feature.apk" &&
            result.arguments[3] == L"--dex-location=/data/app/feature.apk",
        "dex2oat inputs do not match the class-loader context");
}

void RejectsUnsupportedBaseAndPaths() {
    for (const auto& inputs : {
            std::vector<winand::runtime::AppOatDexInput>{},
            {{L"/data/app/base.apk", false}, {L"/data/app/split.apk", false}},
            {{L"", true}}}) {
        bool rejected = false;
        try { (void)winand::runtime::BuildAppOatCompilerInputs(inputs); }
        catch (const std::exception&) { rejected = true; }
        Require(rejected, "Invalid or code-free APK set was accepted");
    }
}

} // namespace

int main() {
    try {
        DetectsOnlyRootDexFiles();
        BuildsOrderedSplitDexInputsAndContext();
        RejectsUnsupportedBaseAndPaths();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
    return 0;
}
