#include "test_process.h"
#include "encoding.h"
#include "json.h"
#include "package_file.h"

#include <iostream>
#include <shellapi.h>
#include <string_view>
#include <vector>

namespace {

using winand::test::Require;
using winand::test::Run;

void TestCommands(const std::filesystem::path& cli, const std::filesystem::path& runtime,
                  const std::filesystem::path& work) {
    // Arrange
    std::filesystem::create_directories(work);
    const auto base = (work / L"base.apk").wstring();
    const auto split = (work / L"split.apk").wstring();
    const auto more = (work / L"more.apk").wstring();
    const auto log = work / L"cli.log";
    std::ofstream(std::filesystem::path(base), std::ios::binary) << "base";
    std::ofstream(std::filesystem::path(split), std::ios::binary) << "split";
    std::ofstream(std::filesystem::path(more), std::ios::binary) << "extra";

    // Act
    const auto help = Run(cli, {L"--help"}, log);
    const auto built = Run(cli, {L"build", base, L"--package", split, L"--package", more,
                                L"--out-dir", (work / L"out").wstring()}, log);
    const auto inspected = Run(cli, {L"app", L"inspect", (work / L"out" / L"base.exe").wstring()}, log);
    const std::vector<std::wstring> invocation{base, L"--package", split, L"--package", more,
                                               L"--winandsys", runtime.wstring(), L"--", L"--", L"--guest"};
    auto shortcut = invocation;
    shortcut.insert(shortcut.begin(), L"run");
    const auto launched = Run(cli, shortcut, log);
    shortcut.insert(shortcut.begin(), L"app");
    const auto nested = Run(cli, shortcut, log);
    const auto extra = Run(cli, {L"app", L"run", base, split}, log);
    const auto bad_name = Run(cli, {L"service", L"status", L"invalid/name",
                                   L"--runtime", (work / L"missing-runtime").wstring()}, log);
    const auto doctor = Run(cli, {L"doctor", L"--winandsys", runtime.wstring()}, log);

    // Assert
    Require(help.code == 0 && help.output.find("  build  ") != std::string::npos &&
        help.output.find("  run  ") != std::string::npos, "Top-level shortcut commands are missing");
    Require(built.code == 0, "Split package build failed");
    Require(inspected.code == 0 && inspected.output.find("split.apk") != std::string::npos &&
        inspected.output.find("more.apk") != std::string::npos, "Inspect did not find both splits");
    Require(launched.code == 42 && nested.code == 42, "Run lost the guest arguments");
    Require(extra.code != 0, "Unexpected positional input accepted");
    Require(bad_name.code != 0 && bad_name.output.find("Expected a service name") != std::string::npos,
        "Invalid service name was not rejected before runtime selection");
    Require(doctor.code == 0 && doctor.output.find("package ABI V1 present") != std::string::npos, "Doctor missed fixture ABI");
}

std::vector<std::string> Payloads(const std::filesystem::path& exe) {
    const winand::PackageFile file(exe);
    std::vector<std::string> bytes;
    for (const auto& package : winand::embedded_packages(file.bytes()))
        bytes.emplace_back(package.bytes.begin(), package.bytes.end());
    return bytes;
}

void TestStubUpdate(const std::filesystem::path& cli, const std::filesystem::path& work) {
    // Arrange
    const auto packaged = work / L"out" / L"base.exe";
    const auto before = Payloads(packaged);
    const auto unrelated = work / L"unrelated.exe";
    std::filesystem::copy_file(cli, unrelated, std::filesystem::copy_options::overwrite_existing);
    const auto unrelated_size = std::filesystem::file_size(unrelated);
    const auto log = work / L"update.log";

    // Act
    const auto updated = Run(cli, {L"app", L"update", packaged.wstring()}, log);
    const auto rejected = Run(cli, {L"app", L"update", unrelated.wstring()}, log);

    // Assert
    Require(before == std::vector<std::string>{"base", "split", "extra"}, "Fixture package bytes were not stored");
    Require(updated.code == 0 && Payloads(packaged) == before, "Stub update changed embedded package bytes");
    Require(rejected.code != 0 && std::filesystem::file_size(unrelated) == unrelated_size,
        "Stub update accepted or changed another executable");
}

void TestJsonCommands(const std::filesystem::path& cli, const std::filesystem::path& runtime,
                      const std::filesystem::path& work) {
    // Arrange
    const auto log = work / L"json.log";
    const auto base = (work / L"base.apk").wstring();
    const auto split = (work / L"split.apk").wstring();
    const auto output = (work / L"json.exe").wstring();
    const auto parse = [](const winand::test::Result& result) {
        return winand::JsonDeserializer::Deserialize(winand::decode_text(result.output, winand::Encoding::Utf8));
    };

    // Act
    const auto build = Run(cli, {L"app", L"build", base, L"-o", output, L"--json"}, log);
    const auto inspect = Run(cli, {L"inspect", output, L"--format", L"json"}, log);
    const auto version = Run(cli, {L"--version", L"--json"}, log);
    const auto help = Run(cli, {L"app", L"build", L"--help", L"--json"}, log);
    const auto bad = Run(cli, {L"app", L"run", base, L"--not-an-option", L"--json"}, log);
    const auto doctor = Run(cli, {L"doctor", L"--json", L"--winandsys", runtime.wstring()}, log);
    const auto services = Run(cli, {L"service", L"list", L"--json"}, log);
    const auto runtimes = Run(cli, {L"runtime", L"list", L"--json"}, log);
    const auto missing_default = Run(cli, {L"runtime", L"default", L"--json"}, log);
    const auto conflicting_default = Run(cli, {L"runtime", L"default", L"--clear", runtime.wstring(), L"--json"}, log);
    const auto apps = Run(cli, {L"app", L"--json", L"list"}, log);
    const auto run = Run(cli, {L"--json", L"app", L"run", base, L"--package", split, L"--winandsys",
        runtime.wstring(), L"--", L"--", L"--json", L"--guest"}, log, 15000, true);

    // Assert
    const auto built_path = parse(build).string({L"output"});
    Require(build.code == 0 && built_path && std::filesystem::equivalent(*built_path, output),
        "Build did not report its output path");
    Require(build.output.starts_with('{') && build.output.find('\n') == build.output.size() - 1,
        "JSON CLI output occupied more than one line");
    Require(inspect.code == 0 && parse(inspect).string({L"package"}).has_value(),
        "Inspect shortcut did not emit its structured package document");
    Require(version.code == 0 && parse(version).string({L"version"}) == L"0.1.0", "Version was not structured");
    const auto help_document = parse(help);
    Require(help.code == 0 && help_document.string({L"usage"}).has_value() &&
        help_document.array_size({L"parameters"}) == 5 &&
        help_document.array_size({L"global_options"}).has_value(),
        "Help did not emit a structured command schema");
    Require(bad.code != 0 && bad.output.find("not-an-option") != std::string::npos,
        "Parse error did not reach the diagnostic output");
    Require(doctor.code == 0 && parse(doctor).boolean({L"runtimes", L"0", L"package_abi_v1"}) == true,
        "Doctor did not report the runtime ABI");
    const auto fs_mode = parse(doctor).string({L"runtimes", L"0", L"fs_mode"});
    const auto syscall_mode = parse(doctor).string({L"runtimes", L"0", L"syscall_mode"});
    Require(fs_mode == L"guest_state_thunks" &&
        syscall_mode == L"fused_call+veh", "Doctor did not report the active AOT fast paths");
    Require(services.code == 0 && parse(services).array_size({L"services"}).has_value(), "Service list was not structured");
    Require(runtimes.code == 0 && parse(runtimes).array_size({L"folders"}).has_value(), "Runtime list broke the stub protocol");
    Require(missing_default.code != 0 && conflicting_default.code != 0,
        "Runtime default must accept exactly one of a folder or --clear");
    Require(apps.code == 0 && parse(apps).array_size({L"apps"}).has_value(), "App list was not structured");
    Require(run.code == 42 && parse(run).number({L"exit_code"}) == 42 &&
        run.error.find("guest CRT output") != std::string::npos &&
        run.error.find("guest Win32 output") != std::string::npos, "Guest output was not isolated from JSON");
}

void WriteIconApk(const std::filesystem::path& path, bool oversized = false) {
    std::string archive, directory;
    const auto integer = [](std::string& out, std::uint32_t value, unsigned width) {
        for (unsigned index = 0; index < width; ++index)
            out.push_back(static_cast<char>((value >> (index * 8)) & 0xff));
    };
    const std::pair<std::string_view, std::string_view> files[] = {
        {"AndroidManifest.xml", R"(<manifest xmlns:android="http://schemas.android.com/apk/res/android"
            package="org.winand.icon"><uses-sdk android:targetSdkVersion="35"/><application
            android:name=".WeatherApp" android:theme="@0x7f010001" android:icon="@mipmap/pick"
            android:roundIcon="@drawable/round">
                <provider android:name="androidx.startup.InitializationProvider"
                    android:authorities="org.winand.icon.androidx-startup" android:exported="false">
                    <meta-data android:name="androidx.work.WorkManagerInitializer"
                        android:value="androidx.startup"/>
                </provider>
                <activity android:name=".Wrong"><intent-filter>
                    <action android:name="android.intent.action.MAIN"/>
                </intent-filter><intent-filter>
                    <category android:name="android.intent.category.LAUNCHER"/>
                </intent-filter></activity>
                <activity android:name=".Main"/>
                <activity-alias android:name=".Launcher" android:targetActivity=".Main"
                    android:theme="@0x7f010002"><intent-filter>
                    <action android:name="android.intent.action.MAIN"/>
                    <category android:name="android.intent.category.LAUNCHER"/>
                </intent-filter></activity-alias>
            </application></manifest>)"},
        {"res/mipmap-anydpi-v26/pick.xml", R"(<adaptive-icon xmlns:android="http://schemas.android.com/apk/res/android">
            <background android:drawable="#ffffff"/><foreground android:drawable="@drawable/mark"/></adaptive-icon>)"},
        {"res/drawable/mark.xml", R"(<vector xmlns:android="http://schemas.android.com/apk/res/android"
            android:viewportWidth="108" android:viewportHeight="108"><path android:pathData="M35,26 L82,54 L35,82 Z"
            android:fillColor="#19a454"/></vector>)"},
        {"res/drawable/round.xml", R"(<vector xmlns:android="http://schemas.android.com/apk/res/android"
            android:viewportWidth="108" android:viewportHeight="108"><path android:pathData="M54,0 A54,54 0,1,0 54,108 A54,54 0,1,0 54,0 Z"
            android:fillColor="#ff0000"/></vector>)"},
    };
    for (const auto& [name, bytes] : files) {
        const auto offset = static_cast<std::uint32_t>(archive.size());
        const auto size = static_cast<std::uint32_t>(bytes.size());
        const auto name_size = static_cast<std::uint32_t>(name.size());
        integer(archive, 0x04034b50, 4);
        integer(archive, 20, 2);
        archive.append(12, '\0');
        integer(archive, size, 4);
        integer(archive, size, 4);
        integer(archive, name_size, 2);
        integer(archive, 0, 2);
        archive.append(name);
        archive.append(bytes);

        integer(directory, 0x02014b50, 4);
        integer(directory, 20, 2);
        integer(directory, 20, 2);
        if (oversized && offset == 0) {
            integer(directory, 0, 2);
            integer(directory, 8, 2);
            directory.append(8, '\0');
        } else {
            directory.append(12, '\0');
        }
        integer(directory, size, 4);
        integer(directory, oversized && offset == 0 ? 1024u * 1024 * 1024 : size, 4);
        integer(directory, name_size, 2);
        directory.append(12, '\0');
        integer(directory, offset, 4);
        directory.append(name);
    }
    const auto start = static_cast<std::uint32_t>(archive.size());
    archive += directory;
    integer(archive, 0x06054b50, 4);
    archive.append(4, '\0');
    integer(archive, std::size(files), 2);
    integer(archive, std::size(files), 2);
    integer(archive, static_cast<std::uint32_t>(directory.size()), 4);
    integer(archive, start, 4);
    integer(archive, 0, 2);
    std::ofstream(path, std::ios::binary) << archive;
}

void TestLauncherActivity(const std::filesystem::path& cli, const std::filesystem::path& work) {
    // Arrange
    std::filesystem::create_directories(work);
    const auto apk = work / L"launcher.apk";
    const auto exe = work / L"launcher.exe";
    WriteIconApk(apk);

    // Act
    const auto result = Run(cli, {L"app", L"inspect", apk.wstring(), L"--json"}, work / L"launcher.log");
    const auto built = Run(cli, {L"app", L"build", apk.wstring(), L"-o", exe.wstring()},
                           work / L"launcher-build.log");
    const DWORD version_size = GetFileVersionInfoSizeW(exe.c_str(), nullptr);
    std::vector<char> version(version_size);
    const bool version_read = version_size && GetFileVersionInfoW(exe.c_str(), 0, version_size, version.data());
    const auto version_string = [&](const wchar_t* name) {
        std::wstring query = L"\\StringFileInfo\\040904B0\\";
        query += name;
        wchar_t* value = nullptr;
        UINT length = 0;
        if (!version_read || !VerQueryValueW(version.data(), query.c_str(),
                reinterpret_cast<void**>(&value), &length) || !value || !length)
            return std::wstring{};
        return std::wstring(value);
    };

    // Assert
    Require(result.code == 0 && result.output.find("\"launcher_activity\":\"org.winand.icon.Main\"") !=
        std::string::npos, "Launcher alias target was not reported");
    Require(built.code == 0 && version_string(L"PackageId") == L"org.winand.icon" &&
        version_string(L"LauncherActivity") == L"org.winand.icon.Main" &&
        version_string(L"ApplicationClass") == L"org.winand.icon.WeatherApp" &&
        version_string(L"ApplicationTheme") == L"2130771969" &&
        version_string(L"ActivityTheme") == L"2130771970" &&
        version_string(L"TargetSdkVersion") == L"35" &&
        version_string(L"StartupInitializerCount") == L"1" &&
        version_string(L"StartupInitializer0") == L"androidx.work.WorkManagerInitializer",
        "Packaged EXE did not retain the Android app bootstrap metadata");
}

void TestAdaptiveIcon(const std::filesystem::path& cli, const std::filesystem::path& work) {
    // Arrange
    std::filesystem::create_directories(work);
    const auto apk = work / L"adaptive.apk";
    const auto exe = work / L"adaptive.exe";
    WriteIconApk(apk);
    const auto oversized = work / L"oversized.apk";
    WriteIconApk(oversized, true);

    // Act
    const auto build = Run(cli, {L"app", L"build", apk.wstring(), L"-o", exe.wstring()}, work / L"icon.log");
    const winand::PackageFile before(exe);
    const std::string executable(before.bytes().begin(), before.bytes().end());
    const auto failed = Run(cli, {L"app", L"build", oversized.wstring(), L"-o", exe.wstring()}, work / L"zip.log");
    const auto bypass = Run(cli, {L"build", oversized.wstring(), L"--no-scan", L"-o", exe.wstring()},
                            work / L"zip.log");
    const auto image = LoadLibraryExW(exe.c_str(), nullptr,
        LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_AS_IMAGE_RESOURCE);
    const auto group = image ? FindResourceW(image, MAKEINTRESOURCEW(1), RT_GROUP_ICON) : nullptr;
    const auto group_data = group ? static_cast<const unsigned char*>(
        LockResource(LoadResource(image, group))) : nullptr;
    const bool has_large_icon = group_data && SizeofResource(image, group) >= 20 &&
        group_data[6] == 0 && group_data[7] == 0;
    const auto icon = image ? FindResourceW(image, MAKEINTRESOURCEW(1), RT_ICON) : nullptr;
    const auto icon_data = icon ? static_cast<const unsigned char*>(
        LockResource(LoadResource(image, icon))) : nullptr;
    constexpr std::size_t center_pixel = 40 + ((256 - 1 - 128) * 256 + 128) * 4;
    constexpr std::size_t corner_pixel = 40 + ((256 - 1) * 256) * 4;
    const bool round_icon_was_selected = icon_data && SizeofResource(image, icon) > center_pixel + 3 &&
        icon_data[center_pixel] < 8 && icon_data[center_pixel + 1] < 8 &&
        icon_data[center_pixel + 2] > 247 && icon_data[center_pixel + 3] > 247 &&
        icon_data[corner_pixel + 3] == 0;
    if (image)
        FreeLibrary(image);

    // Assert
    Require(build.code == 0 && has_large_icon && round_icon_was_selected,
        "Adaptive or round icon was not embedded at the expected 256x256 resolution");
    const winand::PackageFile after(exe);
    Require(executable.find("WINANDEX") != std::string::npos, "Expanded package section missing");
    Require(failed.code != 0 && failed.output.find("ZIP expansion exceeds") != std::string::npos &&
        executable == std::string_view(after.bytes().data(), after.bytes().size()),
        "Unsafe expansion was accepted or changed the existing executable");
    Require(bypass.code != 0 && bypass.output.find("ZIP expansion exceeds") == std::string::npos,
        "The override did not bypass ZIP bomb thresholds or allowed malformed ZIP data");
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    try {
        if (argc == 5 && std::wstring_view(argv[4]) == L"--app-metadata") {
            TestLauncherActivity(argv[1], argv[3]);
            return 0;
        }
        if (argc == 5 && std::wstring_view(argv[4]) == L"--adaptive-icon") {
            TestAdaptiveIcon(argv[1], argv[3]);
            return 0;
        }
        Require(argc == 4, "Expected CLI, runtime directory, and fixture directory");
        TestCommands(argv[1], argv[2], argv[3]);
        TestStubUpdate(argv[1], argv[3]);
        TestLauncherActivity(argv[1], argv[3]);
        TestJsonCommands(argv[1], argv[2], argv[3]);
        TestAdaptiveIcon(argv[1], argv[3]);
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
