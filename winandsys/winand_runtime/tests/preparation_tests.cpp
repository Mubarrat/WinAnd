#include "elf_image.h"
#include "guest_fips.h"
#include "json.h"
#include "package_file.h"

#include <windows.h>

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <initializer_list>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {
namespace fs = std::filesystem;

void Require(bool result, const char* message) {
    if (!result) throw std::runtime_error(message);
}

class Scratch {
public:
    Scratch() {
        wchar_t name[MAX_PATH]{};
        Require(GetTempFileNameW(fs::temp_directory_path().c_str(), L"WAP", 0, name) != 0,
                "Could not reserve preparation fixture path");
        path = name;
        fs::remove(path);
        fs::create_directory(path);
    }
    ~Scratch() {
        std::error_code error;
        fs::remove_all(path, error);
    }
    fs::path path;
};

std::string Read(const fs::path& path) {
    std::ifstream input(path, std::ios::binary);
    Require(static_cast<bool>(input), "Could not read preparation fixture");
    return {std::istreambuf_iterator<char>(input), {}};
}

void Write(const fs::path& path, std::string_view bytes) {
    std::ofstream output(path, std::ios::binary);
    output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    Require(static_cast<bool>(output), "Could not write preparation fixture");
}

DWORD Run(const fs::path& executable, std::initializer_list<std::wstring> args) {
    std::wstring command = L"\"" + executable.wstring() + L"\"";
    for (const auto& arg : args) {
        Require(arg.find(L'"') == std::wstring::npos, "Invalid fixture argument");
        command += L" \"" + arg + L"\"";
    }
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    startup.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE);
    startup.hStdError = GetStdHandle(STD_ERROR_HANDLE);
    PROCESS_INFORMATION process{};
    Require(CreateProcessW(executable.c_str(), command.data(), nullptr, nullptr, TRUE,
                           CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process) != 0,
            "Could not start preparation tool");
    CloseHandle(process.hThread);
    const auto wait = WaitForSingleObject(process.hProcess, 30000);
    DWORD code = 0;
    const bool exited = wait == WAIT_OBJECT_0 && GetExitCodeProcess(process.hProcess, &code);
    if (wait != WAIT_OBJECT_0) {
        TerminateProcess(process.hProcess, 1);
        WaitForSingleObject(process.hProcess, 5000);
    }
    CloseHandle(process.hProcess);
    Require(exited, "Preparation tool exceeded its timeout");
    return code;
}

void Append(std::string& out, uint32_t value, unsigned width) {
    for (unsigned byte = 0; byte < width; ++byte)
        out.push_back(static_cast<char>(value >> (8 * byte)));
}

uint32_t Crc32(std::string_view bytes) {
    uint32_t crc = ~0u;
    for (const unsigned char byte : bytes) {
        crc ^= byte;
        for (int bit = 0; bit < 8; ++bit)
            crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1)));
    }
    return ~crc;
}

struct Entry {
    std::string_view name;
    std::string_view bytes;
    uint32_t attributes = 0;
    uint16_t flags = 0;
};

void WriteApk(const fs::path& path, std::initializer_list<Entry> entries) {
    std::string zip, directory;
    std::vector<Entry> files(entries);
    if (std::ranges::none_of(files, [](const Entry& entry) { return entry.name == "AndroidManifest.xml"; }))
        files.push_back({"AndroidManifest.xml", "fixture"});
    for (const auto& entry : files) {
        const auto offset = static_cast<uint32_t>(zip.size());
        const auto size = static_cast<uint32_t>(entry.bytes.size());
        const auto name_size = static_cast<uint32_t>(entry.name.size());
        const auto crc = Crc32(entry.bytes);
        const auto fields = [&](std::string& out) {
            Append(out, 20, 2); // Minimum supported ZIP version.
            Append(out, entry.flags, 2);
            out.append(6, '\0'); // Stored data and zero DOS time/date.
            Append(out, crc, 4);
            Append(out, size, 4);
            Append(out, size, 4);
            Append(out, name_size, 2);
            Append(out, 0, 2); // No extra fields.
        };
        Append(zip, 0x04034b50, 4);
        fields(zip);
        zip.append(entry.name);
        zip.append(entry.bytes);

        Append(directory, 0x02014b50, 4);
        Append(directory, 0x0314, 2); // Unix file attributes.
        fields(directory);
        directory.append(6, '\0'); // Comment, disk, and internal attributes.
        Append(directory, entry.attributes, 4);
        Append(directory, offset, 4);
        directory.append(entry.name);
    }
    const auto offset = static_cast<uint32_t>(zip.size());
    zip += directory;
    Append(zip, 0x06054b50, 4);
    zip.append(4, '\0');
    Append(zip, static_cast<uint32_t>(files.size()), 2);
    Append(zip, static_cast<uint32_t>(files.size()), 2);
    Append(zip, static_cast<uint32_t>(directory.size()), 4);
    Append(zip, offset, 4);
    Append(zip, 0, 2);
    Write(path, zip);
}

std::string BuildElf(const fs::path& path, const fs::path& clang, const fs::path& linker,
                     bool shared, bool unsupported = false) {
    auto source = path;
    source.replace_extension(L".S");
    std::string assembly = R"(.text
.globl BORINGSSL_bcm_text_start
.type BORINGSSL_bcm_text_start,@object
BORINGSSL_bcm_text_start:
.globl guest_code
.type guest_code,@function
guest_code:
)";
    assembly += unsupported ? "mov %fs:(%rdi), %rax\n" : "mov %fs:0x28, %rax\n";
    assembly += R"(mov %gs:0x18, %r10
syscall
ret
.size guest_code, .-guest_code
.globl BORINGSSL_bcm_text_end
.type BORINGSSL_bcm_text_end,@object
BORINGSSL_bcm_text_end:
.byte 0
.section .rodata
)";
    if (shared) assembly += R"(.globl BORINGSSL_bcm_rodata_start
.type BORINGSSL_bcm_rodata_start,@object
BORINGSSL_bcm_rodata_start:
.byte 1, 2, 3, 4
.globl BORINGSSL_bcm_rodata_end
.type BORINGSSL_bcm_rodata_end,@object
BORINGSSL_bcm_rodata_end:
)";
    if (shared) assembly += R"(.pushsection .text
.globl FIPS_module_hash
.type FIPS_module_hash,@function
FIPS_module_hash:
lea BORINGSSL_bcm_text_hash(%rip), %rax
ret
.size FIPS_module_hash,.-FIPS_module_hash
.popsection
.local BORINGSSL_bcm_text_hash
)";
    else assembly += ".globl BORINGSSL_bcm_text_hash\n";
    assembly += R"(.type BORINGSSL_bcm_text_hash,@object
BORINGSSL_bcm_text_hash:
.zero 32
.size BORINGSSL_bcm_text_hash,32
.byte 0
)";
    Write(source, assembly);
    Require(Run(clang, {L"--target=x86_64-linux-gnu", L"--ld-path=" + linker.wstring(),
                        L"-nostdlib", L"-shared", L"-Wl,--hash-style=sysv,-z,separate-code,-soname,libguest.so",
                        shared ? L"-Wl,--strip-all" : L"-Wl,--discard-none",
                        L"-o", path.wstring(), source.wstring()}) == 0, "Could not build preparation ELF");
    auto bytes = Read(path);
    const winand::elf::Image mapped(bytes);
    const auto address = [&](const char* symbol) {
        const auto* pointer = mapped.FindSymbol(symbol);
        winand::elf::Image::AddressInfo info{};
        Require(pointer && mapped.DescribeAddress(pointer, info), "Fixture symbol is missing");
        return reinterpret_cast<uintptr_t>(pointer) - reinterpret_cast<uintptr_t>(info.base);
    };
    const auto range = [&](const char* first, const char* last, bool executable) {
        const auto from = address(first);
        return winand::elf::FipsFileRange(bytes, from, address(last) - from, executable);
    };
    std::vector ranges{range("BORINGSSL_bcm_text_start", "BORINGSSL_bcm_text_end", true)};
    if (shared) ranges.push_back(range("BORINGSSL_bcm_rodata_start", "BORINGSSL_bcm_rodata_end", false));
    const auto digest = winand::elf::BoringCryptoHmac(bytes, ranges);
    auto digest_address = uint64_t{};
    if (shared) {
        const auto getter = address("FIPS_module_hash");
        const auto code = winand::elf::FipsFileRange(bytes, getter, 8, true);
        int32_t displacement{};
        std::memcpy(&displacement, bytes.data() + code.offset + 3, sizeof(displacement));
        digest_address = static_cast<uint64_t>(static_cast<int64_t>(getter) + 7 + displacement);
    } else {
        digest_address = address("BORINGSSL_bcm_text_hash");
    }
    const auto hash = winand::elf::FipsFileRange(bytes, digest_address, digest.size());
    std::memcpy(bytes.data() + hash.offset, digest.data(), digest.size());
    Write(path, bytes);
    return bytes;
}

void CheckArtifacts(const fs::path& library, const std::string& original) {
    const auto sidecar = [&](const wchar_t* extension) {
        return winand::JsonDeserializer::Load(library.wstring() + extension);
    };
    const auto gs = sidecar(L".winand-gs.json");
    const auto fs_plan = sidecar(L".winand-fs.json");
    const auto syscalls = sidecar(L".winand-syscalls.json");
    const auto tls = sidecar(L".winand-tls.json");
    Require(gs.array_size({L"sites"}) == 1 && fs_plan.array_size({L"sites"}) == 1 &&
            syscalls.array_size({L"syscalls"}) == 1, "Incorrect FS, GS, or syscall site count");
    const auto digest = gs.string({L"sha256"});
    Require(digest && digest->size() == 64 && fs_plan.string({L"sha256"}) == digest &&
            syscalls.string({L"sha256"}) == digest && tls.string({L"sha256"}) == digest &&
            syscalls.string({L"translated_sha256"}) != digest,
            "Translation sidecars disagree about source or prepared image");
    const auto records = tls.string({L"records"});
    Require(records && !records->empty() && Read(library) == original,
            "Missing TLS templates or original ELF changed");
    auto expected = original;
    const auto offset = original.find(std::string_view("\x0f\x05\xc3", 3));
    Require(offset != std::string::npos && original.find(std::string_view("\x0f\x05\xc3", 3), offset + 1)
            == std::string::npos, "Syscall fixture bytes are ambiguous");
    expected[offset + 1] = '\x0b';
    Require(Read(library.wstring() + L".winand-syscalls.elf") == expected,
            "Prepared syscall ELF changed unexpected bytes");
}

void CheckStandalonePlanners(const fs::path& root, const fs::path& library,
                             const fs::path& python, const fs::path& tools,
                             const fs::path& decoder, const std::string& original) {
    const auto cache = root / "gs-cache";
    const auto gs_tool = (tools / "plan_guest_gs.py").wstring();
    const auto input = library.wstring();
    const auto gs_path = fs::path(input + L".winand-gs.json");
    const auto fs_path = fs::path(input + L".winand-fs.json");
    const auto tls_path = fs::path(input + L".winand-tls.json");
    const auto plan_gs = [&] {
        return Run(python, {L"-B", gs_tool, input, L"--cache", cache.wstring(),
                            L"--objdump", decoder.wstring()});
    };
    Require(plan_gs() == 0 && plan_gs() == 0, "Standalone GS planning or cache reuse failed");
    const fs::directory_iterator first(cache);
    Require(first != fs::directory_iterator{} && std::next(first) == fs::directory_iterator{},
            "GS cache should contain a single plan");
    const auto gs = winand::JsonDeserializer::Load(first->path());
    Require(gs.array_size({L"sites"}) == 1 && gs.array_size({L"syscalls"}) == 1 &&
            gs.number({L"sites", L"0", L"absolute_mov64", L"register"}) == 10 &&
            gs.number({L"sites", L"0", L"absolute_mov64", L"displacement"}) == 24,
            "GS planner did not decode the extended-register load");
    Write(gs_path, Read(first->path()));

    const auto duplicate = root / "duplicate.so";
    Write(duplicate, original);
    const auto fs_tool = (tools / "plan_guest_fs.py").wstring();
    Require(Run(python, {L"-B", fs_tool, input, duplicate.wstring(),
                         L"--objdump", decoder.wstring()}) == 0,
            "Standalone FS preparation failed");
    const auto fs_text = Read(fs_path);
    const auto fs_plan = winand::JsonDeserializer::Load(fs_path);
    Require(fs_plan.array_size({L"sites"}) == 1 && fs_plan.number({L"unsupported"}) == 0 &&
            Read(duplicate.wstring() + L".winand-fs.json") == fs_text,
            "FS planner missed a fixed load or generated inconsistent plans");
    Require(Run(python, {L"-B", fs_tool, input, L"--objdump", decoder.wstring()}) == 0 &&
            Read(fs_path) == fs_text, "FS cache changed the translated plan");
    const auto tls_tool = (tools / "prepare_guest_tls.py").wstring();
    const auto prepare_tls = [&] { return Run(python, {L"-B", tls_tool, input}); };
    Require(prepare_tls() == 0, "Standalone TLS template preparation failed");

    const auto templates = winand::JsonDeserializer::Load(tls_path).string({L"records"});
    Require(templates && templates->size() == 2 * 115 * 2 &&
            templates->substr(2 * 115 + 32, 10) == L"01091c0c13",
            "Prepared FS template record has the wrong layout");
    const auto before = Read(tls_path);
    auto stale = fs_text;
    const auto digest = fs_plan.string({L"sha256"});
    Require(digest && !digest->empty(), "FS manifest has no source digest");
    const std::string ascii_digest(digest->begin(), digest->end());
    const auto offset = stale.find(ascii_digest);
    Require(offset != std::string::npos, "Could not locate FS digest fixture");
    stale[offset] = stale[offset] == '0' ? '1' : '0';
    Write(fs_path, stale);
    Require(prepare_tls() != 0 && Read(tls_path) == before,
            "Stale FS plan replaced valid TLS templates");

    const auto open = fs_text.find('{', fs_text.find("\"sites\""));
    const auto close = fs_text.find('}', open);
    Require(open != std::string::npos && close != std::string::npos, "Could not locate FS site fixture");
    auto repeated = fs_text;
    repeated.insert(close + 1, "," + fs_text.substr(open, close - open + 1));
    Write(fs_path, repeated);
    Require(prepare_tls() != 0 && Read(tls_path) == before,
            "Duplicate FS site replaced valid TLS templates");
    const auto offset_field = fs_text.find("\"offset\"", open);
    const auto digits = fs_text.find_first_of("0123456789", offset_field);
    Require(offset_field != std::string::npos && digits != std::string::npos,
            "FS site has no file offset");
    auto mismatched = fs_text;
    mismatched[digits] = mismatched[digits] == '1' ? '2' : '1';
    Write(fs_path, mismatched);
    Require(prepare_tls() != 0 && Read(tls_path) == before,
            "TLS preparation accepted a mismatched file offset");
    Write(fs_path, fs_text);
}

void CheckFsFallback(const fs::path& root, const fs::path& python, const fs::path& tools,
                     const fs::path& decoder, const fs::path& self, const std::string& original) {
    const auto failing = root / "failing-objdump.exe";
    fs::copy_file(self, failing);
    fs::copy_file(self.parent_path() / "libbionic-win.dll", root / "libbionic-win.dll");
    const auto fixture = root / "fallback.so";
    Write(fixture, original);
    const auto plan = fs::path(fixture.wstring() + L".winand-fs.json");
    const auto tool = (tools / "plan_guest_fs.py").wstring();
    const auto run = [&](std::wstring action, std::wstring option) {
        return Run(python, {L"-B", tool, fixture.wstring(), L"--objdump", failing.wstring(),
                            std::move(action), std::move(option)});
    };
    Require(Run(python, {L"-B", tool, fixture.wstring(), L"--objdump", failing.wstring()}) != 0 &&
            !fs::exists(plan), "FS decoder failure published a plan");
    const auto no_load = root / "no-fixed-load.so";
    auto without_fs = original;
    const auto fixed = without_fs.find(std::string_view("\x64\x48\x8b\x04\x25\x28\0\0\0", 9));
    Require(fixed != std::string::npos, "Missing FS candidate in fallback fixture");
    without_fs.replace(fixed, 9, 9, '\x90');
    Write(no_load, without_fs);
    const auto no_load_plan = fs::path(no_load.wstring() + L".winand-fs.json");
    Require(Run(python, {L"-B", tool, fixture.wstring(), no_load.wstring(), L"--objdump",
                         failing.wstring(), L"--allow-incomplete"}) == 0 &&
            !fs::exists(plan) && winand::JsonDeserializer::Load(no_load_plan).array_size({L"sites"}) == 0,
            "Incomplete FS preparation did not retain the successful input");
    Write(plan, "{}");
    Require(Run(python, {L"-B", tool, fixture.wstring(), no_load.wstring(), L"--objdump",
                         failing.wstring(), L"--allow-incomplete"}) != 0 && Read(plan) == "{}",
            "Decoder failure replaced an existing FS plan");
    fs::remove(plan);
    Require(run(L"--fallback-objdump", decoder.wstring()) == 0,
            "FS planner did not recover through the fallback decoder");
    const auto before = Read(plan);
    Require(winand::JsonDeserializer::Load(plan).array_size({L"sites"}) == 1 && Read(fixture) == original,
            "Fallback decoder lost the FS load or changed its source");
    Require(run(L"--fallback-objdump", decoder.wstring()) == 0 && Read(plan) == before,
            "Fallback decoder cache changed the plan");
}

void CheckApkBuild(const fs::path& root, const fs::path& cli,
                   const fs::path& decoder, const std::string& original) {
    const auto apk = root / "native.apk";
    const auto exe = root / "native.exe";
    constexpr std::string_view member = "lib/x86_64/libguest.so";
    WriteApk(apk, {{member, original}});
    const auto source = Read(apk);
    const std::wstring decoder_var = L"WINAND_LLVM_OBJDUMP";
    std::wstring previous(32768, L'\0');
    const auto size = GetEnvironmentVariableW(decoder_var.c_str(), previous.data(),
                                               static_cast<DWORD>(previous.size()));
    Require(size < previous.size(), "Decoder environment path is too long");
    previous.resize(size);
    Require(SetEnvironmentVariableW(decoder_var.c_str(), decoder.c_str()) != 0,
            "Could not configure the test decoder");
    const auto result = Run(cli, {L"app", L"build", apk.wstring(), L"-o", exe.wstring()});
    Require(result == 0, "APK build did not prepare native syscall artifacts");
    const auto packaged = Read(exe);
    const auto missing = root / "missing-objdump.exe";
    Require(SetEnvironmentVariableW(decoder_var.c_str(), missing.c_str()) != 0,
            "Could not configure missing decoder fixture");
    const auto failed = Run(cli, {L"app", L"build", apk.wstring(), L"-o", exe.wstring()});
    SetEnvironmentVariableW(decoder_var.c_str(), previous.empty() ? nullptr : previous.c_str());
    Require(failed != 0 && Read(exe) == packaged, "Failed preparation replaced an existing EXE");
    const auto packages = winand::embedded_packages(packaged);
    Require(packages.size() == 1 &&
            std::string_view(packages.front().bytes.data(), packages.front().bytes.size()) == source &&
            Read(apk) == source, "APK build changed its original package");
    const auto number = [&](size_t offset, unsigned width) {
        uint64_t result = 0;
        for (unsigned i = 0; i < width; ++i)
            result |= static_cast<uint64_t>(static_cast<unsigned char>(packaged.at(offset + i))) << (8 * i);
        return result;
    };
    const auto footer = packaged.rfind("WINANDEX");
    Require(footer != std::string::npos && number(footer + 8, 4) == 1, "APK build did not append expansion records");
    size_t cursor = static_cast<size_t>(number(footer + 12, 8));
    std::string_view image, manifest;
    const std::string prefix = ".winand/prepared/" + std::string(member);
    while (cursor < footer) {
        const auto container = number(cursor + 4, 4);
        const auto name_size = number(cursor + 8, 4);
        const auto data_size = number(cursor + 12, 8);
        cursor += 20 + static_cast<size_t>(container);
        const auto name = std::string_view(packaged).substr(cursor, static_cast<size_t>(name_size));
        cursor += static_cast<size_t>(name_size);
        const auto bytes = std::string_view(packaged).substr(cursor, static_cast<size_t>(data_size));
        cursor += static_cast<size_t>(data_size);
        if (name == prefix + ".winand-syscalls.elf") image = bytes;
        if (name == prefix + ".winand-syscalls.json") manifest = bytes;
    }
    const auto plan = winand::JsonDeserializer::Deserialize(winand::decode_text(manifest));
    const auto digest = plan.string({L"package_sha256"});
    Require(plan.array_size({L"syscalls"}) == 1 && digest && digest->size() == 64,
            "APK build did not bind the prepared image to its package");
    auto expected = original;
    const auto offset = expected.find(std::string_view("\x0f\x05\xc3", 3));
    Require(offset != std::string::npos, "APK fixture syscall bytes are missing");
    expected[offset + 1] = '\x0b';
    Require(image == expected, "APK syscall preparation changed unexpected bytes");
}

void CheckPreparation(wchar_t** argv) {
    const fs::path python = argv[2], tools = argv[3], clang = argv[4], linker = argv[5], decoder = argv[6];
    const Scratch scratch;
    const auto root = scratch.path;
    const auto library = root / "libguest.so";
    const auto original = BuildElf(library, clang, linker, false);
    CheckApkBuild(root, argv[7], decoder, original);
    CheckStandalonePlanners(root, library, python, tools, decoder, original);
    CheckFsFallback(root, python, tools, decoder, argv[0], original);
    const auto shared = root / "shared.so";
    const auto shared_original = BuildElf(shared, clang, linker, true);
    const auto fips_tool = (tools / "prepare_guest_fips.py").wstring();
    Require(Run(python, {L"-B", fips_tool, library.wstring(), shared.wstring(), L"--prepare",
                         L"--objdump", decoder.wstring()}) == 0, "BoringCrypto preparation failed");
    CheckArtifacts(library, original);
    CheckArtifacts(shared, shared_original);
    Require(Run(python, {L"-B", fips_tool, library.wstring(), shared.wstring(), L"--verify"}) == 0,
            "BoringCrypto verification failed");
    const auto fips = winand::JsonDeserializer::Load(library.wstring() + L".winand-fips.json");
    const auto before = fips.string({L"original_expected"});
    const auto after = fips.string({L"translated_expected"});
    Require(before && after && before->size() == 64 && after->size() == 64 && before != after,
            "FIPS manifest did not record the projected integrity digest");
    const auto hash = fips.number({L"symbols", L"BORINGSSL_bcm_text_hash"});
    Require(hash && *hash > 0, "FIPS manifest has no hash location");
    const auto layout_path = root / "layout.json";
    const auto digest = fips.string({L"sha256"});
    const auto text_start = fips.number({L"symbols", L"BORINGSSL_bcm_text_start"});
    const auto text_end = fips.number({L"symbols", L"BORINGSSL_bcm_text_end"});
    Require(digest && text_start && text_end, "FIPS manifest has no source layout");
    const auto layout = [&](std::string digest_text, uint64_t expected_address) {
        Write(layout_path, "{\"sha256\":\"" + digest_text + "\",\"symbols\":{"
            "\"BORINGSSL_bcm_text_start\":" + std::to_string(static_cast<uint64_t>(*text_start)) +
            ",\"BORINGSSL_bcm_text_end\":" + std::to_string(static_cast<uint64_t>(*text_end)) +
            ",\"BORINGSSL_bcm_text_hash\":" + std::to_string(expected_address) + "}}");
        return Run(python, {L"-B", fips_tool, library.wstring(), L"--verify", L"--layout", layout_path.wstring()});
    };
    Require(layout(std::string(64, '0'), static_cast<uint64_t>(*hash)) != 0,
            "FIPS verification accepted a stale source layout");
    Require(layout(std::string(digest->begin(), digest->end()), static_cast<uint64_t>(*text_start)) != 0,
            "FIPS verification accepted overlapping integrity ranges");
    auto bad_hash = original;
    bad_hash[winand::elf::FipsFileRange(original, static_cast<uint64_t>(*hash), 32).offset] ^= 1;
    const auto invalid_fips = root / "invalid-fips.so";
    Write(invalid_fips, bad_hash);
    Require(Run(python, {L"-B", fips_tool, invalid_fips.wstring(), L"--prepare",
                         L"--objdump", decoder.wstring()}) != 0 &&
            !fs::exists(invalid_fips.wstring() + L".winand-gs.json"),
            "Invalid original FIPS hash published translation artifacts");
    const auto stock = root / "stock";
    fs::create_directory(stock);
    const auto crypto = stock / "libcrypto.so";
    const auto other = stock / "libart.so";
    Write(other, shared_original);
    Write(crypto, bad_hash);
    const auto stock_tool = (tools / "prepare_guest_tls.py").wstring();
    const auto prepare_stock = [&] {
        return Run(python, {L"-B", stock_tool, stock.wstring(), L"--stock", L"--objdump", decoder.wstring()});
    };
    Require(prepare_stock() != 0 && !fs::exists(other.wstring() + L".winand-gs.json"),
            "Stock integrity preflight published artifacts despite a bad original digest");
    Write(crypto, original);
    Require(prepare_stock() == 0, "Stock AOT preparation failed");
    CheckArtifacts(crypto, original);
    CheckArtifacts(other, shared_original);
    const auto packed = Read(crypto.wstring() + L".winand-tls.bin");
    Require(packed.starts_with("WATLS001") && packed.size() == 16 + 6 * 32 + 2 * 115 + 8,
            "Stock preparation did not pack the two TLS records and syscall address");
    Require(Run(python, {L"-B", fips_tool, crypto.wstring(), L"--verify"}) == 0,
            "Stock preparation did not produce a valid BoringCrypto integrity sidecar");

    const auto prepared_elf = fs::path(library.wstring() + L".winand-syscalls.elf");
    auto corrupt = Read(prepared_elf);
    corrupt.back() ^= 1;
    Write(prepared_elf, corrupt);
    Require(Run(python, {L"-B", fips_tool, library.wstring(), L"--verify"}) != 0,
            "FIPS verification accepted a corrupt prepared ELF");

    const auto apk_tool = (tools / "prepare_apk_native.py").wstring();
    const auto base = root / "base.apk", split = root / "split.apk", output = root / "output";
    constexpr std::string_view native = "lib/x86_64/libguest.so";
    WriteApk(base, {{"AndroidManifest.xml", "fixture"}});
    const auto clean_base = Read(base);
    const auto run_apk = [&](const fs::path& apk, bool verify, bool with_split = false) {
        const auto action = verify ? L"--verify" : L"--objdump";
        if (verify && with_split)
            return Run(python, {L"-B", apk_tool, apk.wstring(), split.wstring(), L"--out-dir", output.wstring(), action});
        if (verify)
            return Run(python, {L"-B", apk_tool, apk.wstring(), L"--out-dir", output.wstring(), action});
        if (with_split)
            return Run(python, {L"-B", apk_tool, apk.wstring(), split.wstring(), L"--out-dir", output.wstring(),
                                action, decoder.wstring()});
        return Run(python, {L"-B", apk_tool, apk.wstring(), L"--out-dir", output.wstring(), action, decoder.wstring()});
    };
    const auto empty_prepared = Run(python, {L"-B", apk_tool, base.wstring(), L"--out-dir",
        output.wstring(), L"--objdump", (root / "missing-decoder.exe").wstring()});
    Require(empty_prepared == 0 && run_apk(base, true) == 0 && run_apk(base, false) != 0,
            "No-native APK generation failed or could be overwritten");
    Require(Read(base) == clean_base &&
            winand::JsonDeserializer::Load(output / "winand-native.json").array_size({L"libraries"}) == 0,
            "No-native APK was modified or acquired native records");
    WriteApk(base, {{"AndroidManifest.xml", "changed"}});
    Require(run_apk(base, true) != 0, "Verification accepted a stale APK");
    Write(base, clean_base);
    fs::rename(output, root / "empty-generation");

    WriteApk(base, {{"lib/arm64-v8a/libguest.so", "other ABI"}});
    WriteApk(split, {{native, original}});
    Require(run_apk(base, false) != 0 && !fs::exists(output), "Wrong-ABI-only APK was accepted");
    Require(run_apk(base, false, true) == 0 && run_apk(base, true, true) == 0,
            "Explicit x86-64 split preparation failed");
    const auto extracted = output / "lib" / "libguest.so";
    CheckArtifacts(extracted, original);
    Write(extracted.wstring() + L".winand-tls.json", "{}");
    Require(run_apk(base, true, true) != 0, "Verification accepted a corrupt TLS artifact");
    fs::rename(output, root / "split-generation");

    const auto bad = root / "bad.apk";
    const auto reject = [&](std::initializer_list<Entry> entries) {
        WriteApk(bad, entries);
        Require(run_apk(bad, false) != 0 && !fs::exists(output),
                "Invalid APK published a preparation generation");
    };
    reject({{native, "short"}});
    reject({{native, std::string_view(original).substr(0, 64)}});
    auto wrong_abi = original;
    wrong_abi[18] = static_cast<char>(183);
    reject({{native, wrong_abi}});
    reject({{"../escape", "bad"}});
    reject({{"assets\\escape", "bad"}});
    reject({{"nested.apk", "bad"}});
    reject({{native, original, 0120777u << 16}});
    reject({{native, original, 0, 1}});
    reject({{native, original}, {native, original}});
    reject({{native, original}, {"lib/x86_64/alias.so", original}});
    WriteApk(base, {{native, original}});
    Require(run_apk(base, false, true) != 0 && !fs::exists(output), "Duplicate split library was accepted");
    reject({{native, BuildElf(root / "unsupported.so", clang, linker, false, true)}});
}
} // namespace

int RunPreparationTests(wchar_t** argv) {
    try {
        CheckPreparation(argv);
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
