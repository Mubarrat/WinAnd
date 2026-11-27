#include <Windows.h>

#include "libc/sys/ucontext.h"
#include <mutex>
#include "libc/errno.h"

bool winand_is_guest_code(uintptr_t pc) noexcept;

namespace {

static_assert(sizeof(bionic_sigaction) == 32);
static_assert(sizeof(bionic_siginfo_t) == 128 && offsetof(bionic_siginfo_t, si_addr) == 16);
static_assert(sizeof(bionic_ucontext_t) == 816 && offsetof(bionic_ucontext_t, uc_mcontext) == 40);

std::mutex action_mutex;
bionic_sigaction segv_action{};
struct VehRegistration {
    void* handle = nullptr;
    ~VehRegistration() {
        if (handle) RemoveVectoredExceptionHandler(handle);
    }
} registration;
thread_local bool handling;

LONG CALLBACK dispatch_fault(EXCEPTION_POINTERS* exception) {
    const auto& record = *exception->ExceptionRecord;
    auto& context = *exception->ContextRecord;
    if (handling || record.ExceptionCode != EXCEPTION_ACCESS_VIOLATION ||
        record.NumberParameters < 2 || (record.ExceptionFlags & EXCEPTION_NONCONTINUABLE) ||
        !winand_is_guest_code(context.Rip)) return EXCEPTION_CONTINUE_SEARCH;

    bionic_sigaction action{};
    {
        std::unique_lock lock(action_mutex, std::try_to_lock);
        if (!lock) return EXCEPTION_CONTINUE_SEARCH;
        action = segv_action;
        if (reinterpret_cast<uintptr_t>(action.sa_handler) <= 1) return EXCEPTION_CONTINUE_SEARCH;
        if (static_cast<unsigned>(action.sa_flags) & BIONIC_SA_RESETHAND) segv_action = {};
    }

    const auto address = record.ExceptionInformation[1];
    MEMORY_BASIC_INFORMATION region{};
    const bool mapped = VirtualQuery(reinterpret_cast<const void*>(address), &region, sizeof(region)) &&
        region.State == MEM_COMMIT;
    bionic_siginfo_t info{BIONIC_SIGSEGV, 0, mapped ? 2 : 1, 0,
        reinterpret_cast<void*>(address), {}};
    bionic_ucontext_t guest{};
    auto& registers = guest.uc_mcontext.gregs;
    DWORD64* native[] = {
        &context.R8, &context.R9, &context.R10, &context.R11, &context.R12, &context.R13,
        &context.R14, &context.R15, &context.Rdi, &context.Rsi, &context.Rbp, &context.Rbx,
        &context.Rdx, &context.Rax, &context.Rcx, &context.Rsp, &context.Rip
    };
    for (size_t index = 0; index <= REG_RIP; ++index)
        registers[index] = static_cast<int64_t>(*native[index]);
    registers[REG_EFL] = context.EFlags;
    registers[REG_CSGSFS] = context.SegCs | (uint64_t{context.SegGs} << 16) |
        (uint64_t{context.SegFs} << 32) | (uint64_t{context.SegSs} << 48);
    registers[REG_ERR] = (mapped ? 1 : 0) | 4;
    if (record.ExceptionInformation[0] == 1) registers[REG_ERR] |= 2;
    if (record.ExceptionInformation[0] == 8) registers[REG_ERR] |= 16;
    registers[REG_TRAPNO] = 14;
    registers[REG_CR2] = static_cast<int64_t>(address);

    handling = true;
    if (action.sa_flags & BIONIC_SA_SIGINFO) action.sa_sigaction(BIONIC_SIGSEGV, &info, &guest);
    else action.sa_handler(BIONIC_SIGSEGV);
    handling = false;

    for (size_t index = 0; index <= REG_RIP; ++index)
        *native[index] = static_cast<DWORD64>(registers[index]);
    context.EFlags = static_cast<DWORD>(registers[REG_EFL]);
    return EXCEPTION_CONTINUE_EXECUTION;
}

} // namespace

int sigaction(int signal, const bionic_sigaction* action, bionic_sigaction* old_action) {
    if (signal < 1 || signal > 64) {
        errno = 22;
        return -1;
    }
    if (signal != BIONIC_SIGSEGV) {
        errno = 95;
        return -1;
    }
    std::lock_guard lock(action_mutex);
    if (action && reinterpret_cast<uintptr_t>(action->sa_handler) > 1 && !registration.handle) {
        registration.handle = AddVectoredExceptionHandler(1, dispatch_fault);
        if (!registration.handle) {
            errno = 12;
            return -1;
        }
    }
    if (action) {
        const auto next = *action;
        if (old_action) *old_action = segv_action;
        segv_action = next;
    } else if (old_action) {
        *old_action = segv_action;
    }
    return 0;
}

int sigaction64(int signal, const bionic_sigaction* action, bionic_sigaction* old_action) {
    return sigaction(signal, action, old_action);
}
