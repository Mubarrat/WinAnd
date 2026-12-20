#include "elf_image.h"
#include "guest_fips.h"
#include "guest_execution_admission_test_helpers.h"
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

PROCESS_INFORMATION Start(const fs::path &executable, std::initializer_list<std::wstring> args) {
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
    return process;
}

DWORD Wait(PROCESS_INFORMATION process) {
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
                     bool unsupported = false, bool nterp_boundary = false,
                     bool segment_base = false, bool indirect_gs_call = false,
                     bool software_interrupt = false,
                     bool system_transition = false) {
    auto source = path;
    source.replace_extension(L".S");
    std::string assembly = R"(.text
.globl BORINGSSL_bcm_text_start
.type BORINGSSL_bcm_text_start,@object
BORINGSSL_bcm_text_start:
.globl guest_code
.type guest_code,@function
guest_code:
.cfi_startproc
)";
    assembly += unsupported ? "mov %fs:(%rdi), %rax\n" : "mov %fs:0x28, %rax\n";
    if (segment_base)
        assembly += ".byte 0xf3, 0x48, 0x0f, 0xae, 0xd0\n"; // wrfsbase %rax
    assembly += R"(mov %fs:0x58, %r11
mov %gs:0x18, %r10
syscall
ret
.cfi_endproc
.size guest_code, .-guest_code
.globl guest_fused_syscall
.type guest_fused_syscall,@function
guest_fused_syscall:
.cfi_startproc
movl $39, %eax
syscall
ret
.cfi_endproc
.size guest_fused_syscall, .-guest_fused_syscall
.globl guest_call_parser
.type guest_call_parser,@function
guest_call_parser:
.cfi_startproc
callq guest_call_target
ret
.cfi_endproc
.size guest_call_parser, .-guest_call_parser
.globl guest_call_target
.type guest_call_target,@function
guest_call_target:
.cfi_startproc
ret
.cfi_endproc
.size guest_call_target, .-guest_call_target
.globl guest_breakpoint
.type guest_breakpoint,@function
guest_breakpoint:
.cfi_startproc
int3
ret
.cfi_endproc
.size guest_breakpoint, .-guest_breakpoint
)";
    if (nterp_boundary)
        assembly += R"(.globl guest_nterp_boundary
.type guest_nterp_boundary,@function
guest_nterp_boundary:
.cfi_startproc
.byte 0x67, 0xf0, 0x65, 0x48, 0x8b, 0x04, 0x25, 0xe0, 0, 0, 0
.byte 0x67, 0x65, 0xff, 0x34, 0x25, 0xe0, 0, 0, 0
popq %rax
ret
.cfi_endproc
.size guest_nterp_boundary, .-guest_nterp_boundary
)";
    if (indirect_gs_call)
        assembly += R"(.globl guest_indirect_gs_call
.type guest_indirect_gs_call,@function
guest_indirect_gs_call:
.cfi_startproc
callq *%gs:0x1d8
ret
.cfi_endproc
.size guest_indirect_gs_call, .-guest_indirect_gs_call
)";
    if (software_interrupt)
        assembly += R"(.globl guest_linux_int80
.type guest_linux_int80,@function
guest_linux_int80:
.cfi_startproc
int $0x80
ret
.cfi_endproc
.size guest_linux_int80, .-guest_linux_int80
)";
    if (system_transition)
        assembly += R"(.globl guest_sysenter
.type guest_sysenter,@function
guest_sysenter:
.cfi_startproc
sysenter
ret
.cfi_endproc
.size guest_sysenter, .-guest_sysenter
)";
    assembly += R"(.globl BORINGSSL_bcm_text_end
.type BORINGSSL_bcm_text_end,@object
BORINGSSL_bcm_text_end:
.section .rodata
.byte 0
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
                    L"-Wl,--hash-style=sysv,--eh-frame-hdr,-z,separate-code,-soname,libguest.so",
                    shared ? L"-Wl,--strip-all" : L"-Wl,--discard-none", L"-o", path.wstring(), source.wstring()}) == 0,
        "Could not build preparation ELF");
    auto bytes = Read(path);
    const winand::elf::Image mapped(bytes,
        winand::runtime::test::CreateVerifiedEmptyAdmission(bytes));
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
        const auto empty_boot_oat=root/"empty-boot.oat";
        BuildElf(empty_boot_oat,clang,linker,false);
        const auto empty_oatdump=root/"empty-oatdump.json";
        Write(empty_oatdump, "");
        Require(Run(native_prep,{L"aot-plan",empty_boot_oat.wstring(),
                    L"--objdump",decoder.wstring(),L"--oatdump",empty_oatdump.wstring()})!=0 &&
                !fs::exists(empty_boot_oat.wstring()+L".winand-tls.bin") &&
                !fs::exists(empty_boot_oat.wstring()+L".winand-syscalls.bin"),
                "Native OAT preparation published plans without method code ranges");
        auto invalid_symbol_index_image=original;
        const auto read16=[&](size_t offset) {
            return static_cast<uint16_t>(static_cast<unsigned char>(invalid_symbol_index_image[offset])) |
                static_cast<uint16_t>(static_cast<unsigned char>(invalid_symbol_index_image[offset+1])<<8);
        };
        const auto read32=[&](size_t offset) {
            return static_cast<uint32_t>(static_cast<unsigned char>(invalid_symbol_index_image[offset])) |
                (static_cast<uint32_t>(static_cast<unsigned char>(invalid_symbol_index_image[offset+1]))<<8) |
                (static_cast<uint32_t>(static_cast<unsigned char>(invalid_symbol_index_image[offset+2]))<<16) |
                (static_cast<uint32_t>(static_cast<unsigned char>(invalid_symbol_index_image[offset+3]))<<24);
        };
        const auto read64=[&](size_t offset) {
            uint64_t value=0;
            for(size_t byte=0;byte<8;++byte)
                value|=static_cast<uint64_t>(static_cast<unsigned char>(invalid_symbol_index_image[offset+byte]))
                    << (byte*8);
            return value;
        };
        const auto section_offset=read64(40);
        const auto section_size=read16(58);
        const auto section_count=read16(60);
        bool changed_symbol_index=false;
        for(uint16_t section=0;section<section_count;++section) {
            const auto header=static_cast<size_t>(section_offset+static_cast<uint64_t>(section)*section_size);
            if(read32(header+4)!=11) continue; // SHT_DYNSYM
            const auto symbols=static_cast<size_t>(read64(header+24));
            const auto bytes=static_cast<size_t>(read64(header+32));
            const auto entry_size=static_cast<size_t>(read64(header+56));
            if(entry_size<24 || bytes%entry_size) continue;
            for(size_t symbol=1;symbol<bytes/entry_size;++symbol) {
                const auto index_at=symbols+symbol*entry_size+6;
                const auto index=read16(index_at);
                if(index && index<section_count) {
                    const auto invalid=static_cast<uint16_t>(section_count+5);
                    invalid_symbol_index_image[index_at]=static_cast<char>(invalid&0xff);
                    invalid_symbol_index_image[index_at+1]=static_cast<char>(invalid>>8);
                    changed_symbol_index=true;
                    break;
                }
            }
            if(changed_symbol_index) break;
        }
        Require(changed_symbol_index,"Could not create the invalid symbol-index fixture");
        const auto invalid_symbol_index=root/"invalid-symbol-index.so";
        Write(invalid_symbol_index,invalid_symbol_index_image);
        Require(Run(native_prep,{L"aot-plan",invalid_symbol_index.wstring(),L"--objdump",decoder.wstring()})==0 &&
                Read(invalid_symbol_index)==invalid_symbol_index_image,
                "Native AOT preparation did not isolate malformed symbol section indexes to its decoder snapshot");

        Require(Run(native_prep,{L"aot-plan",library.wstring(),L"--objdump",decoder.wstring()})==0,
                "Native binary AOT preparation failed");
        const auto tls=Read(library.wstring()+L".winand-tls.bin");
        const auto syscalls=Read(library.wstring()+L".winand-syscalls.bin");
        const bool plans_valid = tls.starts_with("WATLS007") && tls.size()==128+3*309 &&
                static_cast<unsigned char>(tls[8])==3 &&
                (static_cast<unsigned char>(tls[112+308])&1)!=0 &&
                static_cast<unsigned char>(tls[112+307])!=0 &&
                syscalls.starts_with("WASYSP03") && syscalls.size()==120+2*24 &&
                static_cast<unsigned char>(syscalls[8])==3 &&
                (static_cast<unsigned char>(syscalls[12])&2)!=0 &&
                static_cast<unsigned char>(syscalls[16])==1 && static_cast<unsigned char>(syscalls[20])==1 &&
                !fs::exists(library.wstring()+L".winand-gs.json") &&
                !fs::exists(library.wstring()+L".winand-fs.json") &&
                !fs::exists(library.wstring()+L".winand-tls.json") &&
                !fs::exists(library.wstring()+L".winand-syscalls.json");
        Require(plans_valid,
                "Native preparation emitted missing binary records or a JSON plan");

        const auto concurrent_a = Start(native_prep,
            {L"aot-plan",library.wstring(),L"--objdump",decoder.wstring()});
        const auto concurrent_b = Start(native_prep,
            {L"aot-plan",library.wstring(),L"--objdump",decoder.wstring()});
        Require(Wait(concurrent_a) == 0 && Wait(concurrent_b) == 0,
                "Concurrent AOT preparation failed");
        Require(Read(library.wstring()+L".winand-tls.bin") == tls &&
                Read(library.wstring()+L".winand-syscalls.bin") == syscalls,
                "Concurrent AOT preparation published inconsistent sidecars");
        for (const auto &entry : fs::directory_iterator(root))
            Require(entry.path().filename().wstring().find(L".tmp.") == std::wstring::npos,
                    "Concurrent AOT preparation left temporary output behind");

        const auto nterp_boundary=root/"nterp-boundary.so";
        BuildElf(nterp_boundary,clang,linker,false,false,true);
        Require(Run(native_prep,{L"aot-plan",nterp_boundary.wstring(),L"--objdump",decoder.wstring()})==0,
                "Native AOT preparation failed to recover a GS instruction after overlapping prefix bytes");
        const auto nterp_tls=Read(nterp_boundary.wstring()+L".winand-tls.bin");
        Require(nterp_tls.starts_with("WATLS007") && nterp_tls.size()>128+3*309,
                "Native AOT preparation did not retain the recovered Nterp GS load");
        bool prepared_addr32_gs_push=false;
        for (size_t record=112; record+309<=nterp_tls.size(); record+=309) {
            prepared_addr32_gs_push |=
                static_cast<unsigned char>(nterp_tls[record+17])==9 &&
                static_cast<unsigned char>(nterp_tls[record+21])==0x67 &&
                static_cast<unsigned char>(nterp_tls[record+22])==0x65 &&
                static_cast<unsigned char>(nterp_tls[record+23])==0xff &&
                static_cast<unsigned char>(nterp_tls[record+24])==0x34 &&
                static_cast<unsigned char>(nterp_tls[record+25])==0x25;
        }
        Require(prepared_addr32_gs_push,
                "Native AOT preparation did not emit the shared 32-bit GS push thunk");

        const auto indirect_gs_call=root/"indirect-gs-call.so";
        BuildElf(indirect_gs_call,clang,linker,false,false,false,false,true);
        Require(Run(native_prep,{L"aot-plan",indirect_gs_call.wstring(),L"--objdump",decoder.wstring()})==0,
                "Native AOT preparation failed to encode indirect GS control flow into WATLS007");
        const auto indirect_gs_tls=Read(indirect_gs_call.wstring()+L".winand-tls.bin");
        Require(indirect_gs_tls.size()>=120 &&
                std::memcmp(indirect_gs_tls.data(),"WATLS007",8)==0,
                "Native AOT preparation did not emit WATLS007 for indirect GS control flow");
        uint32_t indirect_gs_cf_count=0;
        std::memcpy(&indirect_gs_cf_count,indirect_gs_tls.data()+16,sizeof(indirect_gs_cf_count));
        Require(indirect_gs_cf_count==1,
                "Native AOT preparation did not record exactly one control-flow site");
        const auto cf_offset=indirect_gs_tls.size()-32;
        const auto cf_kind=static_cast<unsigned char>(indirect_gs_tls[cf_offset+8]);
        const auto cf_flags=static_cast<unsigned char>(indirect_gs_tls[cf_offset+10]);
        Require(cf_kind==1 && cf_flags==0x02,
                "Native AOT preparation recorded unexpected control-flow kind or GS flag");

        const auto linux_int80=root/"linux-int80.so";
        BuildElf(linux_int80,clang,linker,false,false,false,false,false,true);
        Require(Run(native_prep,{L"aot-plan",linux_int80.wstring(),L"--objdump",decoder.wstring()})!=0 &&
                !fs::exists(linux_int80.wstring()+L".winand-syscalls.bin"),
                "Native AOT preparation accepted an unvirtualized Linux INT 0x80 syscall");

        const auto guest_sysenter=root/"guest-sysenter.so";
        BuildElf(guest_sysenter,clang,linker,false,false,false,false,false,false,true);
        Require(Run(native_prep,{L"aot-plan",guest_sysenter.wstring(),L"--objdump",decoder.wstring()})!=0 &&
                !fs::exists(guest_sysenter.wstring()+L".winand-syscalls.bin"),
                "Native AOT preparation accepted an unvirtualized guest SYSENTER");

        const auto host_segment_base=root/"host-segment-base.so";
        BuildElf(host_segment_base,clang,linker,false,false,false,true);
        Require(Run(native_prep,{L"aot-plan",host_segment_base.wstring(),L"--objdump",decoder.wstring()})==0,
                "Native AOT preparation failed to translate guest WRFSBASE into guest-owned state");
        const auto segment_base_plan=Read(host_segment_base.wstring()+L".winand-tls.bin");
        Require(segment_base_plan.starts_with("WATLS007") && segment_base_plan.size()>=128+309,
                "Native AOT preparation omitted its segment-base translation record");
        const auto segment_base_count=static_cast<uint32_t>(
            static_cast<unsigned char>(segment_base_plan[8]) |
            (static_cast<uint32_t>(static_cast<unsigned char>(segment_base_plan[9]))<<8) |
            (static_cast<uint32_t>(static_cast<unsigned char>(segment_base_plan[10]))<<16) |
            (static_cast<uint32_t>(static_cast<unsigned char>(segment_base_plan[11]))<<24));
        bool has_segment_base_record=false;
        for(uint32_t index=0;index<segment_base_count;++index){
            const auto flags=static_cast<unsigned char>(segment_base_plan[112+
                static_cast<size_t>(index)*309+308]);
            has_segment_base_record |= (flags&0x02)!=0;
        }
        Require(has_segment_base_record,
                "Native AOT segment-base translation record was not tagged for load-time validation");

        Require(Run(native_prep,{L"fips-plan",library.wstring()})==0,
                "Native binary FIPS preparation failed");
        const auto fips=Read(library.wstring()+L".winand-fips.bin");
        Require(fips.starts_with("WAFIPS02") && fips.size()==184 &&
                std::memcmp(fips.data()+88,fips.data()+120,32)!=0 &&
                std::memcmp(fips.data()+88,fips.data()+152,32)!=0 &&
                !fs::exists(library.wstring()+L".winand-fips.json"),
                "Native FIPS preparation emitted missing binary records or a JSON plan");

        auto stripped_image=original;
        std::fill(stripped_image.begin()+40,stripped_image.begin()+48,0);
        std::fill(stripped_image.begin()+58,stripped_image.begin()+64,0);
        const auto stripped=root/"stripped-fips.so";
        Write(stripped,stripped_image);
        Require(Run(native_prep,{L"aot-plan",stripped.wstring(),L"--objdump",decoder.wstring()})==0 &&
                Run(native_prep,{L"fips-plan",stripped.wstring(),L"--symbols-elf",library.wstring()})==0,
                "Native FIPS preparation failed to use matching symbols for a stripped ELF");
        const auto stripped_fips=Read(stripped.wstring()+L".winand-fips.bin");
        Require(stripped_fips.starts_with("WAFIPS02") && stripped_fips.size()==184,
                "Native FIPS preparation did not publish a plan from matching external symbols");

        auto mismatched_symbols=original;
        const uint64_t phoff=static_cast<uint64_t>(static_cast<unsigned char>(mismatched_symbols[32])) |
            (static_cast<uint64_t>(static_cast<unsigned char>(mismatched_symbols[33]))<<8) |
            (static_cast<uint64_t>(static_cast<unsigned char>(mismatched_symbols[34]))<<16) |
            (static_cast<uint64_t>(static_cast<unsigned char>(mismatched_symbols[35]))<<24);
        const uint16_t phentsize=static_cast<uint16_t>(static_cast<unsigned char>(mismatched_symbols[54])) |
            (static_cast<uint16_t>(static_cast<unsigned char>(mismatched_symbols[55]))<<8);
        const uint16_t phnum=static_cast<uint16_t>(static_cast<unsigned char>(mismatched_symbols[56])) |
            (static_cast<uint16_t>(static_cast<unsigned char>(mismatched_symbols[57]))<<8);
        bool changed_loadable_byte=false;
        for(uint16_t index=0;index<phnum;++index){
            const auto header=static_cast<size_t>(phoff+static_cast<uint64_t>(index)*phentsize);
            const uint32_t type=static_cast<uint32_t>(static_cast<unsigned char>(mismatched_symbols[header])) |
                (static_cast<uint32_t>(static_cast<unsigned char>(mismatched_symbols[header+1]))<<8) |
                (static_cast<uint32_t>(static_cast<unsigned char>(mismatched_symbols[header+2]))<<16) |
                (static_cast<uint32_t>(static_cast<unsigned char>(mismatched_symbols[header+3]))<<24);
            const uint32_t flags=static_cast<uint32_t>(static_cast<unsigned char>(mismatched_symbols[header+4])) |
                (static_cast<uint32_t>(static_cast<unsigned char>(mismatched_symbols[header+5]))<<8) |
                (static_cast<uint32_t>(static_cast<unsigned char>(mismatched_symbols[header+6]))<<16) |
                (static_cast<uint32_t>(static_cast<unsigned char>(mismatched_symbols[header+7]))<<24);
            if(type==1 && (flags&1)){
                const uint64_t offset=static_cast<uint64_t>(static_cast<unsigned char>(mismatched_symbols[header+8])) |
                    (static_cast<uint64_t>(static_cast<unsigned char>(mismatched_symbols[header+9]))<<8) |
                    (static_cast<uint64_t>(static_cast<unsigned char>(mismatched_symbols[header+10]))<<16) |
                    (static_cast<uint64_t>(static_cast<unsigned char>(mismatched_symbols[header+11]))<<24);
                const uint64_t file_size=static_cast<uint64_t>(static_cast<unsigned char>(mismatched_symbols[header+32])) |
                    (static_cast<uint64_t>(static_cast<unsigned char>(mismatched_symbols[header+33]))<<8) |
                    (static_cast<uint64_t>(static_cast<unsigned char>(mismatched_symbols[header+34]))<<16) |
                    (static_cast<uint64_t>(static_cast<unsigned char>(mismatched_symbols[header+35]))<<24);
                Require(file_size>0 && offset+file_size<=mismatched_symbols.size(),
                        "FIPS fixture has no executable load bytes");
                mismatched_symbols[static_cast<size_t>(offset+file_size/2)]^=1;
                changed_loadable_byte=true;
                break;
            }
        }
        Require(changed_loadable_byte,"FIPS fixture has no executable load segment");
        const auto bad_symbols=root/"mismatched-fips-symbols.so";
        Write(bad_symbols,mismatched_symbols);
        const auto invalid_symbol_source=root/"invalid-symbol-source.so";
        Write(invalid_symbol_source,stripped_image);
        Require(Run(native_prep,{L"aot-plan",invalid_symbol_source.wstring(),L"--objdump",decoder.wstring()})==0,
                "Could not prepare the mismatched symbol source ELF");
        const auto bad_symbol_status=Run(native_prep,{L"fips-plan",invalid_symbol_source.wstring(),
            L"--symbols-elf",bad_symbols.wstring()});
        Require(bad_symbol_status!=0 && !fs::exists(invalid_symbol_source.wstring()+L".winand-fips.bin"),
                "Native FIPS preparation accepted symbols from a different loadable image");

        const winand::PackageFile source(library);
        const auto image=source.bytes();
        const winand::elf::Image mapped(image,
            winand::runtime::test::CreateVerifiedEmptyAdmission(image));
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
