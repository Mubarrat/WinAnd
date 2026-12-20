#include <Windows.h>

#include "libc/sys/ucontext.h"
#include "libc/link.h"
#include "thread_mask.h"
#include <bit>
#include <algorithm>
#include <cstring>
#include <mutex>
#include <new>
#include "libc/unistd.h"
#include "libc/errno.h"
#include "libc/guest_code_identity.h"

bool winand_is_guest_code(uintptr_t pc) noexcept;
using StackCallback = void (BIONIC_CALL *)(void*);
extern "C" BIONIC_CALL void winand_signal_on_stack(void* top, StackCallback callback, void* data);

__asm__(R"(
    .att_syntax
    .text
    .globl winand_signal_on_stack
winand_signal_on_stack:
    pushq %r12
    movq %rsp, %r12
    movq %rdi, %rsp
    andq $-16, %rsp
    movq %rdx, %rdi
    callq *%rsi
    movq %r12, %rsp
    popq %r12
    retq
    .intel_syntax noprefix
)");

namespace {

static_assert(sizeof(bionic_sigaction) == 32);
static_assert(sizeof(bionic_siginfo_t) == 128 && offsetof(bionic_siginfo_t, si_addr) == 16);
static_assert(sizeof(bionic_stack_t) == 24 && offsetof(bionic_stack_t, ss_size) == 16);
static_assert(sizeof(bionic_ucontext_t) == 816 && offsetof(bionic_ucontext_t, uc_mcontext) == 40);

std::mutex action_mutex;
bionic_sigaction actions[65]{};
struct VehRegistration {
    void* handle = nullptr;
    ~VehRegistration() {
        if (handle) RemoveVectoredExceptionHandler(handle);
    }
} registration;
thread_local bool handling;
thread_local bionic_sigset_t blocked;
thread_local bionic_stack_t alternate{nullptr, BIONIC_SS_DISABLE, 0};
thread_local bool on_alternate;
thread_local bionic::ThreadSignals local_signals;
thread_local bionic::ThreadSignals* attached_signals;

bionic::ThreadSignals& thread_signals() {
    return attached_signals ? *attached_signals : local_signals;
}

constexpr bionic_sigset_t bit(int signal) { return uint64_t{1} << (signal - 1); }
constexpr auto unblockable = bit(9) | bit(19);

bionic_stack_t current_alt_stack() {
    auto stack = alternate;
    if (on_alternate) stack.ss_flags = BIONIC_SS_ONSTACK;
    return stack;
}

struct SignalCall {
    int signal;
    const bionic_sigaction& action;
    bionic_siginfo_t& info;
    bionic_ucontext_t* context;
    bool succeeded = true;
};

void BIONIC_CALL invoke_signal(void* argument) {
    auto& call = *static_cast<SignalCall*>(argument);
    const auto handler = (call.action.sa_flags & BIONIC_SA_SIGINFO)
        ? reinterpret_cast<const void*>(call.action.sa_sigaction)
        : reinterpret_cast<const void*>(call.action.sa_handler);

    // Signal actions may be supplied by native host-side tests/adapters, but a
    // handler whose address belongs to the Android guest must never be called
    // at its source address. Resolve it through the generation gate and retain
    // the lease for the complete callback, including nested guest calls.
    if (winand_is_guest_code(reinterpret_cast<uintptr_t>(handler))) {
        const size_t caller_depth = winand_guest_jit_call_depth();
        auto* const shadow = winand_guest_jit_call_begin(handler);
        if (!shadow) {
            call.succeeded = false;
            return;
        }
        __try {
            if (call.action.sa_flags & BIONIC_SA_SIGINFO)
                reinterpret_cast<void (BIONIC_CALL *)(int, bionic_siginfo_t*, void*)>(shadow)(
                    call.signal, &call.info, call.context);
            else
                reinterpret_cast<void (BIONIC_CALL *)(int)>(shadow)(call.signal);
            winand_guest_jit_call_end();
        } __except(EXCEPTION_EXECUTE_HANDLER) {
            // SEH does not run ordinary C++ scope guards. A guest signal
            // handler that faults cannot leave its nested generation leases
            // pinned on this Bionic thread.
            winand_guest_jit_cleanup_to_depth(caller_depth);
            call.succeeded = false;
        }
        return;
    }

    // Host callbacks are retained for the native runtime boundary. This path
    // is not used for addresses classified as guest executable code.
    if (call.action.sa_flags & BIONIC_SA_SIGINFO)
        call.action.sa_sigaction(call.signal, &call.info, call.context);
    else
        call.action.sa_handler(call.signal);
}

bool call_action(int signal, const bionic_sigaction& action, bionic_siginfo_t& info,
                 bionic_ucontext_t* context) {
    const auto before = blocked;
    blocked |= action.sa_mask;
    if (!(action.sa_flags & BIONIC_SA_NODEFER)) blocked |= bit(signal);
    blocked &= ~unblockable;
    SignalCall call{signal, action, info, context};
    if ((action.sa_flags & BIONIC_SA_ONSTACK) && !alternate.ss_flags && !on_alternate) {
        on_alternate = true;
        const auto top = reinterpret_cast<uintptr_t>(alternate.ss_sp) + alternate.ss_size;
        winand_signal_on_stack(reinterpret_cast<void*>(top), invoke_signal, &call);
        on_alternate = false;
    } else {
        invoke_signal(&call);
    }
    blocked = (context ? context->uc_sigmask : before) & ~unblockable;
    return call.succeeded;
}

void fill_software_info(int signal, bionic_siginfo_t& info) {
    info = {};
    info.si_signo = signal;
    info.si_code = -6; // SI_TKILL
    const auto pid = GetCurrentProcessId();
    const uint32_t identity[]{pid, getuid()};
    std::memcpy(&info.si_addr, identity, sizeof(identity));
}

// Callers hold the pending-state lock.
int enqueue(bionic::ThreadSignals& state, const bionic_siginfo_t& info) {
    const int signal = info.si_signo;
    if (signal < 32 && (state.pending & bit(signal))) return 0;
    try {
        state.queued.push_back(info);
    } catch (const std::bad_alloc&) {
        return 11;
    }
    state.pending |= bit(signal);
    return 0;
}

bionic_siginfo_t dequeue(bionic::ThreadSignals& state, int signal) {
    const auto matches = [signal](const bionic_siginfo_t& entry) { return entry.si_signo == signal; };
    const auto first = std::find_if(state.queued.begin(), state.queued.end(), matches);
    const auto result = *first;
    const auto next = state.queued.erase(first);
    if (std::none_of(next, state.queued.end(), matches)) state.pending &= ~bit(signal);
    return result;
}

int deliver_software_signal(bionic_siginfo_t info) {
    const int signal = info.si_signo;
    bionic_sigaction action{};
    {
        std::lock_guard lock(action_mutex);
        action = actions[signal];
        const auto handler = reinterpret_cast<uintptr_t>(action.sa_handler);
        if (handler == 1) return 0;
        if (!handler) {
            if (signal == 17 || signal == 23 || signal == 28) return 0;
            errno = 95;
            return -1;
        }
        if (static_cast<unsigned>(action.sa_flags) & BIONIC_SA_RESETHAND) actions[signal] = {};
    }
    if (!call_action(signal, action, info, nullptr)) {
        errno = 14; // EFAULT: guest signal handler could not be dispatched safely.
        return -1;
    }
    return 0;
}

int raise_software_signal(const bionic_siginfo_t& info) {
    if (!(blocked & bit(info.si_signo))) return deliver_software_signal(info);
    auto& state = thread_signals();
    int error;
    {
        std::lock_guard lock(state.mutex);
        error = enqueue(state, info);
    }
    if (error) { errno = error; return -1; }
    state.changed.notify_one();
    return 0;
}

LONG CALLBACK dispatch_fault(EXCEPTION_POINTERS* exception) {
    const auto& record = *exception->ExceptionRecord;
    auto& context = *exception->ContextRecord;
    const bool breakpoint = record.ExceptionCode == EXCEPTION_BREAKPOINT;
    const bool access_violation = record.ExceptionCode == EXCEPTION_ACCESS_VIOLATION;
    const int signal = breakpoint ? BIONIC_SIGTRAP : BIONIC_SIGSEGV;
    if (handling || (blocked & bit(signal)) || (!breakpoint && !access_violation) ||
        (access_violation && (record.NumberParameters < 2 ||
         (record.ExceptionFlags & EXCEPTION_NONCONTINUABLE))))
        return EXCEPTION_CONTINUE_SEARCH;

    uintptr_t guest_breakpoint_pc = 0;
    if (breakpoint) {
        if (!record.ExceptionAddress || !winand_guest_pc_for_shadow(
                reinterpret_cast<uintptr_t>(record.ExceptionAddress),
                &guest_breakpoint_pc, nullptr))
            return EXCEPTION_CONTINUE_SEARCH;
    } else if (!winand_is_guest_code(context.Rip)) {
        return EXCEPTION_CONTINUE_SEARCH;
    }

    bionic_sigaction action{};
    {
        std::unique_lock lock(action_mutex, std::try_to_lock);
        if (!lock) return EXCEPTION_CONTINUE_SEARCH;
        action = actions[signal];
        const auto handler = reinterpret_cast<uintptr_t>(action.sa_handler);
        if (handler == 1 && breakpoint) return EXCEPTION_CONTINUE_EXECUTION;
        if (handler <= 1) return EXCEPTION_CONTINUE_SEARCH;
        if (static_cast<unsigned>(action.sa_flags) & BIONIC_SA_RESETHAND)
            actions[signal] = {};
    }

    const auto address = breakpoint ? guest_breakpoint_pc
                                    : record.ExceptionInformation[1];
    MEMORY_BASIC_INFORMATION region{};
    const bool mapped = breakpoint ||
        (VirtualQuery(reinterpret_cast<const void*>(address), &region, sizeof(region)) &&
         region.State == MEM_COMMIT);
    bionic_siginfo_t info{signal, 0,
        breakpoint ? BIONIC_TRAP_BRKPT : (mapped ? 2 : 1), 0,
        reinterpret_cast<void*>(address), {}};
    bionic_ucontext_t guest{};
    guest.uc_stack = current_alt_stack();
    guest.uc_sigmask = blocked;
    auto& registers = guest.uc_mcontext.gregs;
    const auto host_rip = static_cast<uintptr_t>(context.Rip);
    uintptr_t guest_rip = 0;
    const bool translated_rip = winand_guest_pc_for_shadow(host_rip, &guest_rip, nullptr);
    DWORD64* native[] = {
        &context.R8, &context.R9, &context.R10, &context.R11, &context.R12, &context.R13,
        &context.R14, &context.R15, &context.Rdi, &context.Rsi, &context.Rbp, &context.Rbx,
        &context.Rdx, &context.Rax, &context.Rcx, &context.Rsp, &context.Rip
    };
    for (size_t index = 0; index <= REG_RIP; ++index)
        registers[index] = static_cast<int64_t>(*native[index]);
    if (breakpoint)
        registers[REG_RIP] = static_cast<int64_t>(guest_breakpoint_pc);
    else if (translated_rip)
        registers[REG_RIP] = static_cast<int64_t>(guest_rip);
    registers[REG_EFL] = context.EFlags;
    registers[REG_CSGSFS] = context.SegCs | (uint64_t{context.SegGs} << 16) |
        (uint64_t{context.SegFs} << 32) | (uint64_t{context.SegSs} << 48);
    if (breakpoint) {
        registers[REG_ERR] = 0;
        registers[REG_TRAPNO] = 3;
        registers[REG_CR2] = 0;
    } else {
        registers[REG_ERR] = (mapped ? 1 : 0) | 4;
        if (record.ExceptionInformation[0] == 1) registers[REG_ERR] |= 2;
        if (record.ExceptionInformation[0] == 8) registers[REG_ERR] |= 16;
        registers[REG_TRAPNO] = 14;
        registers[REG_CR2] = static_cast<int64_t>(address);
    }

    handling = true;
    const bool handler_succeeded = call_action(signal, action, info, &guest);
    handling = false;
    if (!handler_succeeded) return EXCEPTION_CONTINUE_SEARCH;

    // An unchanged guest PC means resume the precise translated instruction
    // that faulted. Redirecting to an arbitrary guest PC requires the WUGE
    // dispatcher and cannot be implemented by copying a source address into
    // Windows RIP.
    if (breakpoint) {
        const auto next_guest_pc = guest_breakpoint_pc + 1;
        if (registers[REG_RIP] != static_cast<int64_t>(guest_breakpoint_pc) &&
            (guest_breakpoint_pc == UINTPTR_MAX ||
             registers[REG_RIP] != static_cast<int64_t>(next_guest_pc)))
            return EXCEPTION_CONTINUE_SEARCH;
    } else if (translated_rip &&
               registers[REG_RIP] != static_cast<int64_t>(guest_rip)) {
        return EXCEPTION_CONTINUE_SEARCH;
    }

    uintptr_t resume_rip = host_rip;
    if (breakpoint) {
        const auto breakpoint_rip = reinterpret_cast<uintptr_t>(record.ExceptionAddress);
        if (host_rip == breakpoint_rip) {
            if (breakpoint_rip == UINTPTR_MAX) return EXCEPTION_CONTINUE_SEARCH;
            resume_rip = breakpoint_rip + 1;
        } else if (breakpoint_rip == UINTPTR_MAX ||
                   host_rip != breakpoint_rip + 1) {
            return EXCEPTION_CONTINUE_SEARCH;
        }
    }

    for (size_t index = 0; index <= REG_RIP; ++index)
        *native[index] = static_cast<DWORD64>(registers[index]);
    if (breakpoint) context.Rip = resume_rip;
    else if (translated_rip) context.Rip = host_rip;
    context.EFlags = static_cast<DWORD>(registers[REG_EFL]);
    return EXCEPTION_CONTINUE_EXECUTION;
}

} // namespace

bionic_signal_handler bionic_signal(int signal, bionic_signal_handler handler) {
    const auto error = reinterpret_cast<bionic_signal_handler>(~uintptr_t{0});
    if (handler == error) { errno = 22; return error; }
    bionic_sigaction action{};
    action.sa_flags = BIONIC_SA_RESTART;
    action.sa_handler = handler;
    bionic_sigaction previous{};
    return sigaction(signal, &action, &previous) == 0 ? previous.sa_handler : error;
}

int sigaction(int signal, const bionic_sigaction* action, bionic_sigaction* old_action) {
    if (signal < 1 || signal > 64 || (action && (signal == 9 || signal == 19))) {
        errno = 22;
        return -1;
    }
    std::lock_guard lock(action_mutex);
    if ((signal == BIONIC_SIGSEGV || signal == BIONIC_SIGTRAP) && action &&
        reinterpret_cast<uintptr_t>(action->sa_handler) > 1 && !registration.handle) {
        registration.handle = AddVectoredExceptionHandler(1, dispatch_fault);
        if (!registration.handle) {
            errno = 12;
            return -1;
        }
    }
    if (action) {
        const auto next = *action;
        if (old_action) *old_action = actions[signal];
        actions[signal] = next;
    } else if (old_action) {
        *old_action = actions[signal];
    }
    return 0;
}

int sigaction64(int signal, const bionic_sigaction* action, bionic_sigaction* old_action) {
    return sigaction(signal, action, old_action);
}

int sigaltstack(const bionic_stack_t* stack, bionic_stack_t* previous) {
    const auto before = current_alt_stack();
    if (stack) {
        const auto next = *stack;
        if (on_alternate) {
            errno = 1;
            return -1;
        }
        if (next.ss_flags == BIONIC_SS_DISABLE) {
            alternate = {nullptr, BIONIC_SS_DISABLE, 0};
        } else {
            if (next.ss_flags || !next.ss_sp ||
                next.ss_size > UINTPTR_MAX - reinterpret_cast<uintptr_t>(next.ss_sp)) {
                errno = 22;
                return -1;
            }
            if (next.ss_size < BIONIC_MINSIGSTKSZ) {
                errno = 12;
                return -1;
            }
            alternate = next;
        }
    }
    if (previous) *previous = before;
    return 0;
}

namespace bionic {
bionic_sigset_t thread_signal_mask() noexcept { return blocked; }
void attach_thread_signals(ThreadSignals* state) noexcept {
    attached_signals = state;
    blocked = state ? state->blocked : 0;
}

int queue_thread_signal(ThreadSignals& state, int signal) {
    if (signal < 0 || signal > 64) return 22;
    if (!signal) return 0;
    {
        std::lock_guard lock(state.mutex);
        if (!(state.blocked & bit(signal))) return 95;
        bionic_siginfo_t info{};
        fill_software_info(signal, info);
        const int result = enqueue(state, info);
        if (result) return result;
    }
    state.changed.notify_one();
    return 0;
}
}

int pthread_sigmask64(int how, const bionic_sigset64_t* mask, bionic_sigset64_t* old) {
    if (!mask) {
        if (old) *old = blocked;
        return 0;
    }
    const auto previous = blocked;
    switch (how) {
    case BIONIC_SIG_BLOCK: blocked |= *mask; break;
    case BIONIC_SIG_UNBLOCK: blocked &= ~*mask; break;
    case BIONIC_SIG_SETMASK: blocked = *mask; break;
    default: return 22;
    }
    blocked &= ~unblockable;
    if (old) *old = previous;
    const int saved = errno;
    auto& state = thread_signals();
    {
        std::lock_guard lock(state.mutex);
        state.blocked = blocked;
    }
    for (;;) {
        bionic_siginfo_t info{};
        {
            std::lock_guard lock(state.mutex);
            const auto ready = state.pending & ~blocked;
            if (!ready) break;
            info = dequeue(state, std::countr_zero(ready) + 1);
        }
        deliver_software_signal(info);
    }
    errno = saved;
    return 0;
}

int pthread_sigmask(int how, const bionic_sigset_t* mask, bionic_sigset_t* old) {
    return pthread_sigmask64(how, mask, old);
}

int sigprocmask64(int how, const bionic_sigset64_t* mask, bionic_sigset64_t* old) {
    const int result = pthread_sigmask64(how, mask, old);
    if (!result) return 0;
    errno = result;
    return -1;
}

int sigprocmask(int how, const bionic_sigset_t* mask, bionic_sigset_t* old) {
    return sigprocmask64(how, mask, old);
}

int bionic_raise(int signal) {
    if (signal < 1 || signal > 64) {
        errno = 22;
        return -1;
    }
    bionic_siginfo_t info{};
    fill_software_info(signal, info);
    return raise_software_signal(info);
}

int sigqueue(int process, int signal, bionic_sigval value) {
    static_assert(offsetof(bionic_siginfo_t, reserved) == 24 && sizeof(value) == 8);
    if (signal < 0 || signal > 64 || process <= 0) { errno = 22; return -1; }
    if (process != getpid()) { errno = 3; return -1; }
    if (!signal) return 0;
    bionic_siginfo_t info{};
    fill_software_info(signal, info);
    info.si_code = -1; // SI_QUEUE
    std::memcpy(&info.reserved[0], &value, sizeof(value));
    return raise_software_signal(info);
}

int sigwaitinfo64(const bionic_sigset64_t* mask, bionic_siginfo_t* info) {
    if (!mask || !(*mask & ~unblockable)) {
        errno = 22;
        return -1;
    }
    const auto wanted = *mask & ~unblockable;
    auto& state = thread_signals();
    std::unique_lock lock(state.mutex);
    state.changed.wait(lock, [&] { return (state.pending & wanted) != 0; });
    const int signal = std::countr_zero(state.pending & wanted) + 1;
    const auto queued = dequeue(state, signal);
    if (info) *info = queued;
    return signal;
}

int sigwaitinfo(const bionic_sigset_t* mask, bionic_siginfo_t* info) {
    return sigwaitinfo64(mask, info);
}
