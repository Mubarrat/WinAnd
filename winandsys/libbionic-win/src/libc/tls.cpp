#include "libc/tls.h"
#include "libc/link.h"
#include "libc/sys/random.h"
#include "libc/stdlib.h"
#include "libdl/image_lifetime.h"

#include <Windows.h>
#include <intrin.h>

#include <algorithm>
#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <new>
#include <vector>
#include "libc/errno.h"

extern "C" unsigned long _tls_index;
extern "C" uintptr_t winand_read_fs();
extern "C" void winand_write_fs(uintptr_t);

__asm__(R"(
    .att_syntax
    .text
    .globl winand_read_fs
winand_read_fs:
    rdfsbase %rax
    retq
    .globl winand_write_fs
winand_write_fs:
    wrfsbase %rcx
    retq
    .intel_syntax noprefix
)");

namespace {

struct Module {
    std::vector<unsigned char> initialization;
    size_t size;
    size_t alignment;
};

struct Block {
    void* data;
    std::align_val_t alignment;

    explicit Block(const Module& module)
        : data(::operator new(module.size, std::align_val_t(module.alignment))),
          alignment(std::align_val_t(module.alignment)) {
        std::memset(data, 0, module.size);
        if (!module.initialization.empty()) {
            std::memcpy(data, module.initialization.data(), module.initialization.size());
        }
    }
    Block(const Block&) = delete;
    ~Block() { ::operator delete(data, alignment); }
};

std::mutex modules_mutex;
std::map<uint64_t, Module> modules;
uint64_t next_module = 1;
std::once_flag guest_fs_probe_once;
bool guest_fs_hardware = false;  // wrfsbase faults or is not preserved: never install
bool guest_fs_writable = false;  // wrfsbase executes + readback works (may not survive switches)
using Destructor = void (BIONIC_CALL *)(void*);
struct Registration {
    Destructor callback;
    void* argument;
    std::shared_ptr<const void> image;
};

struct ThreadState;
thread_local ThreadState* live_thread_state;

struct ThreadState {
    std::map<uint64_t, Block> blocks;
    std::vector<Registration> pending;

    ThreadState() { live_thread_state = this; }
    ~ThreadState() {
        drain();
        live_thread_state = nullptr;
    }

    void drain() {
        if (pending.empty()) return;
        const winand::GuestFsScope fs;
        while (!pending.empty()) {
            auto next = std::move(pending.back());
            pending.pop_back();
            next.callback(next.argument);
        }
    }
};

ThreadState& thread_state() {
    thread_local ThreadState state;
    return state;
}
// Keep the Bionic slots at their existing offsets. The optional WinAnd ART
// compiler uses the following slot to load the emulated GS base via FS.
constexpr size_t art_thread_base_slot = 11;
static_assert(art_thread_base_slot * sizeof(uintptr_t) == 88);
alignas(16) thread_local uintptr_t guest_slots[art_thread_base_slot + 1]{};
thread_local unsigned guest_fs_depth;
thread_local unsigned guest_gs_translation_depth;
thread_local uintptr_t guest_native_fs_base;
// Process-wide count of level-2 VEH guest-TLS recoveries (see the
// bug-reporting comment in recover_guest_tls_load).
std::atomic<unsigned long long> guest_fs_recoveries{0};

// Diagnostic: report guest-code access violations this handler does not
// recover (first few per process), so a fatal fault is identifiable from
// stderr alone; attaching a debugger perturbs the timing that triggers it.
std::atomic<unsigned long long> unrecovered_avs{0};

void report_unrecovered_av(EXCEPTION_POINTERS* pointers) {
    const auto& fault = *pointers->ExceptionRecord;
    const auto& cpu = *pointers->ContextRecord;
    const auto hit = unrecovered_avs.fetch_add(1, std::memory_order_relaxed) + 1;
    if (hit > 8) return;
    unsigned char bytes[16]{};
    unsigned char pre_bytes[32]{};
    __try {
        const auto* code = reinterpret_cast<const unsigned char*>(cpu.Rip);
        for (unsigned index = 0; index < sizeof(bytes); ++index) bytes[index] = code[index];
        for (unsigned index = 0; index < sizeof(pre_bytes); ++index)
            pre_bytes[index] = code[index - sizeof(pre_bytes)];
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    // Return-address chain hint: scan upward from RSP for plausible guest
    // return addresses (helps identify the caller without a debugger).
    unsigned long long frames[6]{};
    unsigned frame_count = 0;
    __try {
        const auto* stack = reinterpret_cast<const unsigned long long*>(cpu.Rsp);
        for (unsigned index = 0; index < 64 && frame_count < 6; ++index) {
            const unsigned long long candidate = stack[index];
            if (candidate && winand_is_guest_code_range(candidate, 1))
                frames[frame_count++] = candidate;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    char rip_desc[256]{};
    char frame_desc[3][256]{};
    winand_describe_guest_address(cpu.Rip, rip_desc, sizeof(rip_desc));
    for (unsigned index = 0; index < 3 && index < frame_count; ++index)
        winand_describe_guest_address(frames[index], frame_desc[index], sizeof(frame_desc[index]));
    std::fprintf(stderr,
        "[WinAnd FS] unrecovered AV #%llu: tid=%lu rip=%#llx (%s) addr=%#llx access=%s "
        "fs_depth=%u slots11=%#llx guest_code=%d bytes=%02x %02x %02x %02x %02x %02x %02x %02x\n"
        "  regs: rax=%#llx rcx=%#llx rdx=%#llx rbx=%#llx rsp=%#llx rbp=%#llx rsi=%#llx rdi=%#llx "
        "r8=%#llx r9=%#llx r10=%#llx r11=%#llx r12=%#llx r13=%#llx r14=%#llx r15=%#llx\n"
        "  stack guest addrs: %d [%#llx] [%#llx] [%#llx] [%#llx] [%#llx] [%#llx]\n"
        "  frames: %s | %s | %s\n"
        "  pre-bytes[-32..0]: %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x\n",
        hit, ::GetCurrentThreadId(),
        static_cast<unsigned long long>(cpu.Rip),
        rip_desc[0] ? rip_desc : "?",
        fault.NumberParameters >= 2
            ? static_cast<unsigned long long>(fault.ExceptionInformation[1]) : 0ULL,
        fault.NumberParameters >= 1 && fault.ExceptionInformation[0] ? "write" : "read",
        guest_fs_depth,
        static_cast<unsigned long long>(guest_slots[art_thread_base_slot]),
        winand_is_guest_code_range(cpu.Rip, 1) ? 1 : 0,
        bytes[0], bytes[1], bytes[2], bytes[3], bytes[4], bytes[5], bytes[6], bytes[7],
        static_cast<unsigned long long>(cpu.Rax), static_cast<unsigned long long>(cpu.Rcx),
        static_cast<unsigned long long>(cpu.Rdx), static_cast<unsigned long long>(cpu.Rbx),
        static_cast<unsigned long long>(cpu.Rsp), static_cast<unsigned long long>(cpu.Rbp),
        static_cast<unsigned long long>(cpu.Rsi), static_cast<unsigned long long>(cpu.Rdi),
        static_cast<unsigned long long>(cpu.R8), static_cast<unsigned long long>(cpu.R9),
        static_cast<unsigned long long>(cpu.R10), static_cast<unsigned long long>(cpu.R11),
        static_cast<unsigned long long>(cpu.R12), static_cast<unsigned long long>(cpu.R13),
        static_cast<unsigned long long>(cpu.R14), static_cast<unsigned long long>(cpu.R15),
        static_cast<int>(frame_count), frames[0], frames[1], frames[2], frames[3], frames[4], frames[5],
        frame_desc[0][0] ? frame_desc[0] : "?", frame_desc[1][0] ? frame_desc[1] : "?",
        frame_desc[2][0] ? frame_desc[2] : "?",
        pre_bytes[0], pre_bytes[1], pre_bytes[2], pre_bytes[3], pre_bytes[4], pre_bytes[5],
        pre_bytes[6], pre_bytes[7], pre_bytes[8], pre_bytes[9], pre_bytes[10], pre_bytes[11],
        pre_bytes[12], pre_bytes[13], pre_bytes[14], pre_bytes[15], pre_bytes[16], pre_bytes[17],
        pre_bytes[18], pre_bytes[19], pre_bytes[20], pre_bytes[21], pre_bytes[22], pre_bytes[23],
        pre_bytes[24], pre_bytes[25], pre_bytes[26], pre_bytes[27], pre_bytes[28], pre_bytes[29],
        pre_bytes[30], pre_bytes[31]);
    std::fflush(stderr);
}

LONG CALLBACK recover_guest_tls_load(EXCEPTION_POINTERS* pointers) {
    const auto& fault = *pointers->ExceptionRecord;
    auto& cpu = *pointers->ContextRecord;
    if (!guest_fs_depth || fault.ExceptionCode != EXCEPTION_ACCESS_VIOLATION ||
        fault.NumberParameters < 2 || fault.ExceptionInformation[0] != 0) {
        if (fault.ExceptionCode == EXCEPTION_ACCESS_VIOLATION &&
            winand_is_guest_code_range(cpu.Rip, 1))
            report_unrecovered_av(pointers);
        return EXCEPTION_CONTINUE_SEARCH;
    }
    const auto offset = fault.ExceptionInformation[1];
    if (offset >= sizeof(guest_slots) || offset % sizeof(uintptr_t) ||
        (fault.ExceptionFlags & EXCEPTION_NONCONTINUABLE) ||
        !winand_is_guest_code_range(cpu.Rip, 9)) {
        if (winand_is_guest_code_range(cpu.Rip, 1))
            report_unrecovered_av(pointers);
        return EXCEPTION_CONTINUE_SEARCH;
    }

    // Windows can reset FS on a kernel transition. Recover the canonical
    // Android x86-64 fixed TLS slot load without changing the Windows TEB in GS.
    const auto* instruction = reinterpret_cast<const unsigned char*>(cpu.Rip);
    if (instruction[0] != 0x64 || (instruction[1] & 0xfb) != 0x48 ||
        instruction[2] != 0x8b || (instruction[3] & 0xc7) != 4 ||
        instruction[4] != 0x25 || instruction[5] != offset ||
        instruction[6] || instruction[7] || instruction[8]) {
        report_unrecovered_av(pointers);
        return EXCEPTION_CONTINUE_SEARCH;
    }
    DWORD64* registers[] = {&cpu.Rax, &cpu.Rcx, &cpu.Rdx, &cpu.Rbx, &cpu.Rsp, &cpu.Rbp,
                            &cpu.Rsi, &cpu.Rdi, &cpu.R8, &cpu.R9, &cpu.R10, &cpu.R11,
                            &cpu.R12, &cpu.R13, &cpu.R14, &cpu.R15};
    const unsigned destination = ((instruction[3] >> 3) & 7) | ((instruction[1] & 4) << 1);
    if (destination == 4) return EXCEPTION_CONTINUE_SEARCH;
    // Level-2 recovery is a last resort and must never be silent: report
    // every hit (throttled). In hardware-FS mode any hit means the OS reset
    // a preserved FS base, which is a bug worth filing.
    const auto hit = guest_fs_recoveries.fetch_add(1, std::memory_order_relaxed) + 1;
    if (hit <= 16 || hit % 1024 == 0) {
        if (hit <= 16)
            std::fprintf(stderr,
                "[WinAnd FS] VEH recovery #%llu: rip=%#llx offset=%#llx hardware_fs=%d writable_fs=%d\n",
                hit, static_cast<unsigned long long>(cpu.Rip),
                static_cast<unsigned long long>(offset),
                guest_fs_hardware ? 1 : 0, guest_fs_writable ? 1 : 0);
        else
            std::fprintf(stderr, "[WinAnd FS] VEH recoveries so far: %llu\n", hit);
        std::fflush(stderr);
        ::OutputDebugStringA("[WinAnd FS] VEH guest TLS recovery (last-resort handler)\n");
    }
    if (guest_fs_writable && guest_slots[0]) {
        // FS was reset by a kernel transition/thread switch: reinstall the
        // guest base and retry the faulting instruction against real
        // memory. Subsequent accesses are free until the next reset, so
        // this collapses per-access emulation traps to per-reset reinstalls.
        winand_write_fs(guest_slots[0]);
        if (winand_read_fs() == guest_slots[0])
            return EXCEPTION_CONTINUE_EXECUTION;
    }
    *registers[destination] = guest_slots[offset / sizeof(uintptr_t)];
    cpu.Rip += 9;
    return EXCEPTION_CONTINUE_EXECUTION;
}

struct StackGuardRecovery {
    void* handler = AddVectoredExceptionHandler(1, recover_guest_tls_load);
    ~StackGuardRecovery() { if (handler) RemoveVectoredExceptionHandler(handler); }
};

bool set_guest_fs(uintptr_t address, uintptr_t* previous) {
    __try {
        const auto saved = winand_read_fs();
        winand_write_fs(address);
        *previous = saved;
        return true;
    } __except(GetExceptionCode() == EXCEPTION_ILLEGAL_INSTRUCTION ?
               EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) {
        return false;
    }
}

bool probe_guest_fs_hardware() noexcept {
    int registers[4]{};
    __cpuid(registers, 0);
    if (registers[0] < 7) return false;
    __cpuidex(registers, 7, 0);
    if (!(registers[1] & 1)) return false;

    constexpr uintptr_t probe_base = 0x12345000;
    uintptr_t original = 0;
    volatile LONG have_original = 0;
    volatile LONG changed = 0;
    volatile LONG preserved = 0;
    volatile LONG writable = 0;
    __try {
        __try {
            original = winand_read_fs();
            have_original = 1;
            winand_write_fs(probe_base);
            changed = 1;
            // Writable = wrfsbase executes and reads back immediately, even
            // if Windows zeroes FS on the next context/kernel switch. An
            // opportunistic install then serves guest FS accesses until
            // the next reset (reinstalled by the VEH recovery), instead of
            // faulting on every access.
            writable = winand_read_fs() == probe_base;
            // A zero return means no other thread was scheduled, so this did
            // not test whether Windows preserves the FS base on a switch.
            const BOOL switched = SwitchToThread();
            preserved = switched != FALSE && winand_read_fs() == probe_base;
        } __finally {
            if (have_original && changed) winand_write_fs(original);
        }
    } __except(EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    guest_fs_writable = writable != 0;
    return preserved != 0;
}

} // namespace

bool winand_guest_fs_hardware_available(void) {
    std::call_once(guest_fs_probe_once, [] { guest_fs_hardware = probe_guest_fs_hardware(); });
    return guest_fs_hardware;
}

LONG winand_recover_guest_tls_load(EXCEPTION_POINTERS* pointers) {
    return recover_guest_tls_load(pointers);
}

unsigned long long winand_guest_fs_recovery_count(void) {
    return guest_fs_recoveries.load(std::memory_order_relaxed);
}

// Reinstalls the guest FS base if a kernel transition reset it. Called from
// guest-syscall dispatch paths so compiled guest code resumes with a valid
// FS instead of faulting on its next TLS access. Cheap when FS is intact
// (one rdfsbase + compare).
void winand_reinstall_guest_fs(void) {
    if (guest_fs_depth && guest_fs_writable && guest_slots[0] &&
        winand_read_fs() != guest_slots[0])
        winand_write_fs(guest_slots[0]);
}

int winand_enter_guest_fs(uintptr_t* previous) {
    if (!previous) return -1;
    if (!guest_slots[0]) {
        if (!guest_slots[5]) {
            uintptr_t guard = 0;
            if (getrandom(&guard, sizeof(guard), 0) != sizeof(guard)) return -1;
            guest_slots[5] = guard & ~uintptr_t{0xff};
        }
        guest_slots[0] = reinterpret_cast<uintptr_t>(guest_slots);
    }
    static const StackGuardRecovery recovery;
    if (!recovery.handler) return -1;
    if (winand_guest_fs_hardware_available() || guest_fs_writable) {
        // Install opportunistically: even when Windows does not preserve
        // the user FS base across switches, guest FS accesses hit real
        // memory until the next reset (the VEH recovery reinstalls).
        if (!set_guest_fs(guest_slots[0], previous)) return -1;
        if (!guest_fs_depth) guest_native_fs_base = *previous;
    } else {
        *previous = 0;
    }
    ++guest_fs_depth;
    return 0;
}

void android_reset_stack_guards() {
    uintptr_t guard = 0;
    if (getrandom(&guard, sizeof(guard), 0) != sizeof(guard)) bionic_abort();
    guest_slots[5] = guard & ~uintptr_t{0xff};
}

void winand_leave_guest_fs(uintptr_t previous) {
    --guest_fs_depth;
    if (winand_guest_fs_hardware_available() || guest_fs_writable)
        winand_write_fs(previous);
}

void winand_restore_native_fs_for_exit(void) {
    if ((winand_guest_fs_hardware_available() || guest_fs_writable) && guest_fs_depth)
        winand_write_fs(guest_native_fs_base);
    guest_fs_depth = 0;
    guest_gs_translation_depth = 0;
}

bool winand_guest_gs_translation_active() {
    return guest_gs_translation_depth != 0;
}

void winand_enter_guest_gs_translation() {
    ++guest_gs_translation_depth;
}

void winand_leave_guest_gs_translation() {
    --guest_gs_translation_depth;
}

uintptr_t winand_guest_gs_base() {
    return guest_slots[art_thread_base_slot];
}

// The packed layout uses a TLS vector index in the upper half and a byte
// offset within the module TLS block in the lower half.
uint64_t winand_guest_fs_static_tls_layout() {
    const auto* blocks = reinterpret_cast<const uintptr_t*>(__readgsqword(0x58));
    if (!blocks || !blocks[_tls_index]) return UINT64_MAX;
    const auto address = reinterpret_cast<uintptr_t>(guest_slots);
    if (address < blocks[_tls_index]) return UINT64_MAX;
    const auto offset = address - blocks[_tls_index];
    if (offset > UINT32_MAX) return UINT64_MAX;
    return (uint64_t{_tls_index} << 32) | static_cast<uint32_t>(offset);
}

uint64_t winand_guest_gs_static_tls_layout() {
    const auto* blocks = reinterpret_cast<const uintptr_t*>(__readgsqword(0x58));
    const auto offset = reinterpret_cast<uintptr_t>(&guest_slots[art_thread_base_slot]) -
                        blocks[_tls_index];
    return (uint64_t{_tls_index} << 32) | static_cast<uint32_t>(offset);
}

int winand_guest_arch_prctl(int operation, uintptr_t argument) {
    constexpr int set_gs = 0x1001;
    constexpr int set_fs = 0x1002;
    constexpr int get_fs = 0x1003;
    constexpr int get_gs = 0x1004;
    switch (operation) {
        case get_fs:
            if (!argument) {
                errno = 14;
                return -1;
            }
            *reinterpret_cast<uintptr_t*>(argument) = guest_fs_depth ? guest_slots[0] : 0;
            return 0;
        case set_fs:
            if (guest_fs_depth && argument == guest_slots[0]) {
                if (winand_guest_fs_hardware_available() || guest_fs_writable)
                    winand_write_fs(argument);
                return 0;
            }
            errno = 95;
            return -1;
        case set_gs:
        case get_gs:
            if (!guest_gs_translation_depth) {
                errno = 95;
                return -1;
            }
            if (operation == set_gs) {
                // Linux user-space bases occupy the lower canonical address range.
                if (argument >= (uintptr_t{1} << 47)) {
                    errno = 1;
                    return -1;
                }
                guest_slots[art_thread_base_slot] = argument;
                return 0;
            }
            __try {
                *reinterpret_cast<uintptr_t*>(argument) = winand_guest_gs_base();
                return 0;
            } __except(GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION ?
                       EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) {
                errno = 14;
                return -1;
            }
        default:
            errno = 22;
            return -1;
    }
}

uint64_t winand_tls_register(const void* initialization, size_t initialized_size, size_t size,
                            size_t alignment) {
    if (!size || initialized_size > size || (initialized_size && !initialization) ||
        !std::has_single_bit(alignment)) return 0;
    try {
        Module module{{}, size, (std::max)(alignment, alignof(std::max_align_t))};
        if (initialized_size) {
            const auto* bytes = static_cast<const unsigned char*>(initialization);
            module.initialization.assign(bytes, bytes + initialized_size);
        }
        std::lock_guard lock(modules_mutex);
        if (!next_module) return 0;
        const auto id = next_module++;
        modules.emplace(id, std::move(module));
        return id;
    } catch (const std::bad_alloc&) {
        return 0;
    }
}

void winand_tls_unregister(uint64_t module) {
    std::lock_guard lock(modules_mutex);
    modules.erase(module);
    if (live_thread_state) live_thread_state->blocks.erase(module);
}

void* __tls_get_addr(const bionic_tls_index* index) {
    if (!index) return nullptr;
    try {
        std::lock_guard lock(modules_mutex);
        const auto module = modules.find(index->module);
        if (module == modules.end() || index->offset >= module->second.size) return nullptr;
        auto block = thread_state().blocks.try_emplace(index->module, module->second).first;
        return static_cast<unsigned char*>(block->second.data) + index->offset;
    } catch (const std::bad_alloc&) {
        return nullptr;
    }
}

void* winand_tls_peek(uint64_t module) {
    if (!live_thread_state) return nullptr;
    const auto& blocks = live_thread_state->blocks;
    const auto entry = blocks.find(module);
    return entry == blocks.end() ? nullptr : entry->second.data;
}

namespace bionic {
void finalize_thread_destructors() {
    if (live_thread_state) live_thread_state->drain();
}
}

namespace bionic { void cleanup_pthread_keys(); }

void winand_cleanup_guest_thread() {
    bionic::finalize_thread_destructors();
    bionic::cleanup_pthread_keys();
}

extern "C" BIONIC_API int __cxa_thread_atexit_impl(Destructor callback, void* argument, void* dso) {
    if (!callback) return -1;
    try {
        auto image = bionic::pin_elf_image(reinterpret_cast<uintptr_t>(dso));
        if (!image) image = bionic::pin_elf_image(reinterpret_cast<uintptr_t>(callback));
        thread_state().pending.push_back({callback, argument, std::move(image)});
        return 0;
    } catch (const std::bad_alloc&) {
        return -1;
    }
}
