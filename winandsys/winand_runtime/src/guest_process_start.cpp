#include "guest_process_start.h"
#include "elf_image.h"
#include "libc/tls.h"
#include "libc/guest_code_identity.h"

#include <Windows.h>
#include <bcrypt.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <limits>
#include <stdexcept>

namespace winand::runtime {
namespace {

extern "C" __declspec(noreturn) void winand_enter_guest_process(void*, void*);

__asm__(R"(
    .att_syntax
    .text
    .globl winand_enter_guest_process
winand_enter_guest_process:
    movq %rcx, %rsp
    xorq %rbp, %rbp
    jmp *%rdx
    .intel_syntax noprefix
)");

struct GuestFiberContext {
    winand::elf::Image* image;
    const std::vector<std::string>* arguments;
    const std::vector<std::string>* environment;
    const std::string* executable_path;
    std::wstring error;
};

void WINAPI RunGuestFiber(void* parameter) noexcept {
    auto& context = *static_cast<GuestFiberContext*>(parameter);
    try {
        ULONG_PTR low = 0;
        ULONG_PTR high = 0;
        ::GetCurrentThreadStackLimits(&low, &high);
        if (!low || high <= low)
            throw std::runtime_error("Windows did not provide guest fiber stack limits");
        std::uintptr_t current_stack_pointer = 0;
        __asm__ volatile("movq %%rsp, %0" : "=r"(current_stack_pointer));
        constexpr std::size_t kHostStackSeparation = 64 * 1024;
        if (current_stack_pointer <= low + kHostStackSeparation)
            throw std::runtime_error("Windows guest fiber has no room for an isolated process stack");
        const auto guest_stack_high = (std::min)(
            static_cast<std::uintptr_t>(high), current_stack_pointer - kHostStackSeparation);
        const auto& image = *context.image;
        const GuestElfEntryInfo info{
            reinterpret_cast<std::uintptr_t>(image.EntryPoint()),
            reinterpret_cast<std::uintptr_t>(image.ProgramHeaders()),
            image.ProgramHeaderEntrySize(), image.ProgramHeaderCount(), *context.executable_path};
        auto stack = std::span(reinterpret_cast<std::byte*>(low),
                               static_cast<std::size_t>(guest_stack_high - low));
        auto* initial_stack = BuildGuestInitialStack(
            stack, *context.arguments, *context.environment, info);
        const winand::GuestFsScope fs;
        const winand::GuestGsTranslationScope gs;
        if (!fs.active()) throw std::runtime_error("Could not install guest Bionic TLS");

        // ELF process entry is a guest-controlled indirect entry just like an
        // initializer or callback. Resolve it through the publication registry
        // and retain its generation lease for the lifetime of this process.
        // The process entry is noreturn: Bionic terminates the child process,
        // which releases the lease together with the address space.
        auto* const shadow_entry = winand_guest_jit_call_begin(image.EntryPoint());
        if (!shadow_entry)
            throw std::runtime_error("ELF process entry has no dispatchable WUGE generation");
        winand_enter_guest_process(initial_stack, shadow_entry);
    } catch (const std::exception& error) {
        context.error.assign(error.what(), error.what() + std::strlen(error.what()));
    } catch (...) {
        context.error = L"Unknown failure while starting the Android guest ELF";
    }
}

constexpr std::size_t kMaximumArguments = 4096;
constexpr std::size_t kMaximumEnvironmentEntries = 32768;
constexpr std::size_t kMaximumStringBytes = 1024 * 1024;
constexpr std::size_t kMaximumAuxvEntries = 32;

std::uintptr_t Address(const std::byte* value) {
    return reinterpret_cast<std::uintptr_t>(value);
}

void ValidateString(const std::string& value, const char* label, std::size_t& total) {
    if (value.empty() || value.find('\0') != std::string::npos ||
        value.size() >= kMaximumStringBytes ||
        total > kMaximumStringBytes - value.size() - 1)
        throw std::runtime_error(std::string("Invalid or oversized guest ") + label);
    total += value.size() + 1;
}

} // namespace

void* BuildGuestInitialStack(std::span<std::byte> stack,
                             const std::vector<std::string>& arguments,
                             const std::vector<std::string>& environment,
                             const GuestElfEntryInfo& image) {
    if (arguments.empty() || arguments.size() > kMaximumArguments ||
        environment.size() > kMaximumEnvironmentEntries || !image.entry_point ||
        !image.program_headers || image.program_header_entry_size != 56 ||
        !image.program_header_count || image.executable_path.empty() ||
        image.executable_path.find('\0') != std::string::npos)
        throw std::runtime_error("Invalid guest ELF process startup metadata");

    std::size_t string_bytes = 0;
    for (std::size_t index = 0; index < arguments.size(); ++index) {
        ValidateString(arguments[index], "argv entry", string_bytes);
    }
    for (std::size_t index = 0; index < environment.size(); ++index) {
        const auto& entry = environment[index];
        ValidateString(entry, "environment entry", string_bytes);
        const auto separator = entry.find('=');
        if (separator == std::string::npos || separator == 0)
            throw std::runtime_error("Guest environment entries must use NAME=VALUE form");
    }
    ValidateString(image.executable_path, "executable path", string_bytes);
    static constexpr char platform_text[] = "x86_64";
    string_bytes += sizeof(platform_text);
    constexpr std::size_t random_size = 16;
    if (string_bytes > stack.size() || stack.size() > std::numeric_limits<std::uintptr_t>::max() - Address(stack.data()))
        throw std::runtime_error("Guest process stack is too small or overflows its address range");

    std::size_t cursor = stack.size();
    const auto push = [&](const void* source, std::size_t size, std::size_t& at) -> std::uintptr_t {
        if (size > at) throw std::runtime_error("Guest process stack is too small");
        at -= size;
        std::memcpy(stack.data() + at, source, size);
        return Address(stack.data() + at);
    };
    const auto push_string = [&](const std::string& value, std::size_t& at) {
        const char zero = '\0';
        if (sizeof(zero) > at || value.size() + 1 > at)
            throw std::runtime_error("Guest process stack is too small");
        at -= sizeof(zero);
        stack[at] = std::byte{};
        at -= value.size();
        std::memcpy(stack.data() + at, value.data(), value.size());
        return Address(stack.data() + at);
    };

    std::array<std::uint8_t, random_size> random{};
    if (::BCryptGenRandom(nullptr, random.data(), static_cast<ULONG>(random.size()),
                          BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0)
        throw std::runtime_error("Cannot create guest process startup randomness");
    const auto random_address = push(random.data(), random.size(), cursor);
    const auto platform_address = push(platform_text, sizeof(platform_text), cursor);
    const auto executable_address = push_string(image.executable_path, cursor);

    std::vector<std::uintptr_t> environment_addresses;
    environment_addresses.reserve(environment.size());
    for (auto entry = environment.rbegin(); entry != environment.rend(); ++entry)
        environment_addresses.push_back(push_string(*entry, cursor));
    std::ranges::reverse(environment_addresses);

    std::vector<std::uintptr_t> argument_addresses;
    argument_addresses.reserve(arguments.size());
    for (auto argument = arguments.rbegin(); argument != arguments.rend(); ++argument)
        argument_addresses.push_back(push_string(*argument, cursor));
    std::ranges::reverse(argument_addresses);

    std::array<GuestAuxv, kMaximumAuxvEntries> auxv{};
    std::size_t auxv_count = 0;
    const auto add_auxv = [&](GuestAuxvType type, std::uintptr_t value) {
        if (auxv_count + 1 >= auxv.size())
            throw std::runtime_error("Guest auxiliary vector exceeds its bound");
        auxv[auxv_count++] = {static_cast<std::uintptr_t>(type), value};
    };
    add_auxv(GuestAuxvType::program_headers, image.program_headers);
    add_auxv(GuestAuxvType::program_header_entry_size, image.program_header_entry_size);
    add_auxv(GuestAuxvType::program_header_count, image.program_header_count);
    add_auxv(GuestAuxvType::page_size, 4096);
    add_auxv(GuestAuxvType::base, 0);
    add_auxv(GuestAuxvType::flags, 0);
    add_auxv(GuestAuxvType::entry, image.entry_point);
    add_auxv(GuestAuxvType::real_uid, 0);
    add_auxv(GuestAuxvType::effective_uid, 0);
    add_auxv(GuestAuxvType::real_gid, 0);
    add_auxv(GuestAuxvType::effective_gid, 0);
    add_auxv(GuestAuxvType::hardware_capabilities, 0);
    add_auxv(GuestAuxvType::secure, 0);
    add_auxv(GuestAuxvType::random_bytes, random_address);
    add_auxv(GuestAuxvType::hardware_capabilities_2, 0);
    add_auxv(GuestAuxvType::platform, platform_address);
    add_auxv(GuestAuxvType::executable_filename, executable_address);
    auxv[auxv_count++] = {static_cast<std::uintptr_t>(GuestAuxvType::null_value), 0};

    const std::size_t word_count = 1 + argument_addresses.size() + 1 +
        environment_addresses.size() + 1 + auxv_count * 2;
    if (word_count > std::numeric_limits<std::size_t>::max() / sizeof(std::uintptr_t))
        throw std::runtime_error("Guest process stack layout overflows");
    const auto table_size = word_count * sizeof(std::uintptr_t);
    const auto absolute_end = Address(stack.data()) + cursor;
    if (table_size > absolute_end - Address(stack.data()))
        throw std::runtime_error("Guest process stack is too small for argv, envp, and auxv");
    const auto unaligned_start = absolute_end - table_size;
    const auto initial_sp = unaligned_start & ~std::uintptr_t{15};
    if (initial_sp < Address(stack.data()))
        throw std::runtime_error("Guest process stack is too small for alignment padding");

    auto* output = reinterpret_cast<std::uintptr_t*>(initial_sp);
    *output++ = argument_addresses.size();
    for (const auto value : argument_addresses) *output++ = value;
    *output++ = 0;
    for (const auto value : environment_addresses) *output++ = value;
    *output++ = 0;
    std::memcpy(output, auxv.data(), auxv_count * sizeof(GuestAuxv));
    return reinterpret_cast<void*>(initial_sp);
}

bool RunGuestElfProcess(winand::elf::Image& image,
                        const std::vector<std::string>& arguments,
                        const std::vector<std::string>& environment,
                        const std::string& executable_path,
                        std::wstring& error) noexcept {
    error.clear();
    if (!image.IsExecutionAdmitted()) {
        error = L"The mapped ELF has no validated WUGE execution admission";
        return false;
    }
    if (!image.EntryPoint() || !image.ProgramHeaders() || !image.ProgramHeaderCount()) {
        error = L"The mapped ELF has no validated process entry metadata";
        return false;
    }
    bool converted = false;
    if (!::IsThreadAFiber()) {
        if (!::ConvertThreadToFiberEx(nullptr, FIBER_FLAG_FLOAT_SWITCH)) {
            error = L"Could not convert the worker thread to a Windows fiber";
            return false;
        }
        converted = true;
    }
    GuestFiberContext context{&image, &arguments, &environment, &executable_path, {}};
    void* fiber = ::CreateFiberEx(2 * 1024 * 1024, 8 * 1024 * 1024,
        FIBER_FLAG_FLOAT_SWITCH, RunGuestFiber, &context);
    if (!fiber) {
        if (converted) ::ConvertFiberToThread();
        error = L"Could not allocate the Android guest fiber";
        return false;
    }
    ::SwitchToFiber(fiber);
    ::DeleteFiber(fiber);
    if (converted) ::ConvertFiberToThread();
    error = std::move(context.error);
    return false;
}

} // namespace winand::runtime
