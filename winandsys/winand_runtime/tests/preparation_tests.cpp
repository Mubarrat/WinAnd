#include "elf_image.h"
#include "guest_fips.h"
#include "package_file.h"

#include <windows.h>

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {
namespace fs = std::filesystem;

void Require(bool result, const char *message) {
    if (!result)
        throw std::runtime_error(message);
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

std::string Read(const fs::path &path) {
    std::ifstream input(path, std::ios::binary);
    Require(static_cast<bool>(input), "Could not read preparation fixture");
    return {std::istreambuf_iterator<char>(input), {}};
}

void Write(const fs::path &path, std::string_view bytes) {
    std::ofstream output(path, std::ios::binary);
    output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    Require(static_cast<bool>(output), "Could not write preparation fixture");
}

DWORD Run(const fs::path &executable, std::initializer_list<std::wstring> args) {
    std::wstring command = L"\"" + executable.wstring() + L"\"";
    for (const auto &arg : args) {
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
    Require(CreateProcessW(executable.c_str(), command.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr,
                           nullptr, &startup, &process) != 0,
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

std::string BuildElf(const fs::path &path, const fs::path &clang, const fs::path &linker, bool shared,
                     bool unsupported = false) {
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
.globl guest_fused_syscall
.type guest_fused_syscall,@function
guest_fused_syscall:
movl $39, %eax
syscall
ret
.size guest_fused_syscall, .-guest_fused_syscall
.globl BORINGSSL_bcm_text_end
.type BORINGSSL_bcm_text_end,@object
BORINGSSL_bcm_text_end:
.byte 0
.section .rodata
)";
    if (shared)
        assembly += R"(.globl BORINGSSL_bcm_rodata_start
.type BORINGSSL_bcm_rodata_start,@object
BORINGSSL_bcm_rodata_start:
.byte 1, 2, 3, 4
.globl BORINGSSL_bcm_rodata_end
.type BORINGSSL_bcm_rodata_end,@object
BORINGSSL_bcm_rodata_end:
)";
    if (shared)
        assembly += R"(.pushsection .text
.globl FIPS_module_hash
.type FIPS_module_hash,@function
FIPS_module_hash:
lea BORINGSSL_bcm_text_hash(%rip), %rax
ret
.size FIPS_module_hash,.-FIPS_module_hash
.popsection
.local BORINGSSL_bcm_text_hash
)";
    else
        assembly += ".globl BORINGSSL_bcm_text_hash\n";
    assembly += R"(.type BORINGSSL_bcm_text_hash,@object
BORINGSSL_bcm_text_hash:
.zero 32
.size BORINGSSL_bcm_text_hash,32
.byte 0
)";
    Write(source, assembly);
    Require(
        Run(clang, {L"--target=x86_64-linux-gnu", L"--ld-path=" + linker.wstring(), L"-nostdlib", L"-shared",
                    L"-Wl,--hash-style=sysv,-z,separate-code,-soname,libguest.so",
                    shared ? L"-Wl,--strip-all" : L"-Wl,--discard-none", L"-o", path.wstring(), source.wstring()}) == 0,
        "Could not build preparation ELF");
    auto bytes = Read(path);
    const winand::elf::Image mapped(bytes);
    const auto address = [&](const char *symbol) {
        const auto *pointer = mapped.FindSymbol(symbol);
        winand::elf::Image::AddressInfo info{};
        Require(pointer && mapped.DescribeAddress(pointer, info), "Fixture symbol is missing");
        return reinterpret_cast<uintptr_t>(pointer) - reinterpret_cast<uintptr_t>(info.base);
    };
    const auto range = [&](const char *first, const char *last, bool executable) {
        const auto from = address(first);
        return winand::elf::FipsFileRange(bytes, from, address(last) - from, executable);
    };
    std::vector ranges{range("BORINGSSL_bcm_text_start", "BORINGSSL_bcm_text_end", true)};
    if (shared)
        ranges.push_back(range("BORINGSSL_bcm_rodata_start", "BORINGSSL_bcm_rodata_end", false));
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

void CheckPreparation(wchar_t **argv) {
    {
        const fs::path native_prep=argv[2], clang=argv[3], linker=argv[4], decoder=argv[5];
        const Scratch scratch;
        const auto root=scratch.path;
        const auto library=root/"native-aot.so";
        const auto original=BuildElf(library,clang,linker,false);
        Require(Run(native_prep,{L"aot-plan",library.wstring(),L"--objdump",decoder.wstring()})==0,
                "Native binary AOT preparation failed");
        const auto tls=Read(library.wstring()+L".winand-tls.bin");
        const auto syscalls=Read(library.wstring()+L".winand-syscalls.bin");
        Require(tls.starts_with("WATLS002") && tls.size()==112+2*115 &&
                static_cast<unsigned char>(tls[8])==2 &&
                syscalls.starts_with("WASYSP01") && syscalls.size()==120+2*24 &&
                static_cast<unsigned char>(syscalls[16])==1 && static_cast<unsigned char>(syscalls[20])==1 &&
                !fs::exists(library.wstring()+L".winand-gs.json") &&
                !fs::exists(library.wstring()+L".winand-fs.json") &&
                !fs::exists(library.wstring()+L".winand-tls.json") &&
                !fs::exists(library.wstring()+L".winand-syscalls.json"),
                "Native preparation emitted missing binary records or a JSON plan");
        Require(Run(native_prep,{L"fips-plan",library.wstring()})==0,
                "Native binary FIPS preparation failed");
        const auto fips=Read(library.wstring()+L".winand-fips.bin");
        Require(fips.starts_with("WAFIPS02") && fips.size()==184 &&
                std::memcmp(fips.data()+88,fips.data()+120,32)!=0 &&
                std::memcmp(fips.data()+88,fips.data()+152,32)!=0 &&
                !fs::exists(library.wstring()+L".winand-fips.json"),
                "Native FIPS preparation emitted missing binary records or a JSON plan");

        const winand::PackageFile source(library);
        const auto image=source.bytes();
        const winand::elf::Image mapped(image);
        const auto* hash_pointer=mapped.FindSymbol("BORINGSSL_bcm_text_hash");
        winand::elf::Image::AddressInfo info{};
        Require(hash_pointer && mapped.DescribeAddress(hash_pointer,info),"Missing FIPS hash fixture symbol");
        auto corrupt=std::string(image.begin(),image.end());
        const auto hash_address=reinterpret_cast<uintptr_t>(hash_pointer)-reinterpret_cast<uintptr_t>(info.base);
        const auto range=winand::elf::FipsFileRange(image,hash_address,32);
        corrupt[range.offset]^=1;
        const auto invalid=root/"invalid-fips.so";
        Write(invalid,corrupt);
        Require(Run(native_prep,{L"fips-plan",invalid.wstring()})!=0 &&
                !fs::exists(invalid.wstring()+L".winand-fips.bin"),
                "Native FIPS preparation accepted a mismatched original integrity digest");

        const auto unsupported=root/"unsupported.so";
        BuildElf(unsupported,clang,linker,false,true);
        Require(Run(native_prep,{L"aot-plan",unsupported.wstring(),L"--objdump",decoder.wstring()})!=0 &&
                !fs::exists(unsupported.wstring()+L".winand-tls.bin"),
                "Native AOT preparation published a plan for an unsupported FS instruction");
        return;
    }
}
} // namespace

int RunPreparationTests(wchar_t **argv) {
    try {
        CheckPreparation(argv);
        return 0;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
