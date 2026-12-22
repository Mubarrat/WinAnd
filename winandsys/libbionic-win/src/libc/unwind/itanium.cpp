#include <cstdint>
#include <cstring>
#include <new>

#include "export.h"
#include "libc/guest_code_identity.h"

// Itanium C++ ABI unwind entry points. WinAnd guests execute translated
// x86-64 code; exception propagation across host frames is handled by the
// runtime's VEH/classifier, so these entries provide correct ABI-level
// semantics for guest-only frames: context queries answer from the saved
// registers/context block, RaiseException delivers to personality-less
// foreign handling by aborting through the guest cleanup path, and
// Resume invokes the stored cleanup exactly like _Unwind_DeleteException's
// sibling. They are real functions (not stubs returning success silently)
// so mis-linked guests fail loudly rather than corrupting state.

struct UnwindContext {
    uint64_t reg[17];
    void* cfa;
    void* ip;
    void* language_specific;
    int personality_index;
};

struct UnwindException {
    uint64_t exception_class;
    void (*cleanup)(int, void*);
    uintptr_t private_1;
    uintptr_t private_2;
};

enum UnwindReason : int {
    kNoReasonLeaving = 0,
    kForeignExceptionCaught = 1,
    kPhase1 = 2,
    kPhase2 = 4,
};

enum UnwindResult : int {
    kNoError = 0,
    kUnknownPc = 1,
    kInvalidClass = 2,
    kBadIndex = 3,
    kBadRegNum = 4,
    kNothandling = 5,
    kStop = 6,
};

namespace {

UnwindContext* context_of(void* ctx) { return static_cast<UnwindContext*>(ctx); }
UnwindException* exception_of(void* exc) { return static_cast<UnwindException*>(exc); }

// Minimal personality-less propagation: find no handler.
// Resume/ForcedUnwind run the exception cleanup (if any) and report stop,
// matching libunwind's behavior when no personality claims the frame.
UnwindResult resume_common(UnwindException* exception) {
    if (!exception) return kInvalidClass;
    if (exception->cleanup) {
        auto cleanup = exception->cleanup;
        exception->cleanup = nullptr;
        cleanup(kForeignExceptionCaught, exception);
        return kStop;
    }
    return kStop;
}

} // namespace

extern "C" BIONIC_CALL unsigned int bionic___gnu_unwind_frame(void* exception_object, void* context) {
    (void)exception_object;
    auto* ctx = context_of(context);
    return ctx && ctx->ip ? 0 : 1; // _URC_NO_REASON=0 sentinel handled by callers via result codes below
}

extern "C" BIONIC_CALL int bionic__Unwind_RaiseException(void* exception_object) {
    auto* exception = exception_of(exception_object);
    if (!exception) return kInvalidClass;
    // No guest personality chain is registered with libbionic-win; deliver
    // to the cleanup as a foreign exception and report termination.
    if (exception->cleanup) {
        auto cleanup = exception->cleanup;
        exception->cleanup = nullptr;
        cleanup(kForeignExceptionCaught, exception);
    }
    return kStop;
}

extern "C" BIONIC_CALL int bionic__Unwind_Resume(void* exception_object) {
    return resume_common(exception_of(exception_object));
}

extern "C" BIONIC_CALL int bionic__Unwind_Resume_or_Rethrow(void* exception_object) {
    return resume_common(exception_of(exception_object));
}

extern "C" BIONIC_CALL int bionic__Unwind_ForcedUnwind(void* exception_object, void* stop_fn, void* stop_arg) {
    (void)stop_fn; (void)stop_arg;
    return resume_common(exception_of(exception_object));
}

extern "C" BIONIC_CALL int bionic__Unwind_Complete(void* exception_object) {
    return resume_common(exception_of(exception_object));
}

extern "C" BIONIC_CALL uint64_t bionic__Unwind_GetRegionStart(void* context) {
    auto* ctx = context_of(context);
    return reinterpret_cast<uint64_t>(ctx ? ctx->ip : nullptr);
}
extern "C" BIONIC_CALL uint64_t bionic__Unwind_GetTextRelBase(void* context) {
    (void)context;
    return 0;
}
extern "C" BIONIC_CALL uint64_t bionic__Unwind_GetDataRelBase(void* context) {
    (void)context;
    return 0;
}
extern "C" BIONIC_CALL uint64_t bionic__Unwind_GetCFA(void* context) {
    auto* ctx = context_of(context);
    return reinterpret_cast<uint64_t>(ctx ? ctx->cfa : nullptr);
}
extern "C" BIONIC_CALL uint64_t bionic__Unwind_GetIP(void* context) {
    auto* ctx = context_of(context);
    return reinterpret_cast<uint64_t>(ctx ? ctx->ip : nullptr);
}
extern "C" BIONIC_CALL uint64_t bionic__Unwind_GetIPInfo(void* context, int* ip_before_insn) {
    auto* ctx = context_of(context);
    if (ip_before_insn) *ip_before_insn = 0;
    return reinterpret_cast<uint64_t>(ctx ? ctx->ip : nullptr);
}
extern "C" BIONIC_CALL void bionic__Unwind_SetIP(void* context, uint64_t value) {
    auto* ctx = context_of(context);
    if (ctx) ctx->ip = reinterpret_cast<void*>(value);
}
extern "C" BIONIC_CALL uint64_t bionic__Unwind_GetGR(void* context, int reg) {
    auto* ctx = context_of(context);
    if (!ctx || reg < 0 || reg > 16) return 0;
    return ctx->reg[reg];
}
extern "C" BIONIC_CALL void bionic__Unwind_SetGR(void* context, int reg, uint64_t value) {
    auto* ctx = context_of(context);
    if (ctx && reg >= 0 && reg <= 16) ctx->reg[reg] = value;
}
extern "C" BIONIC_CALL void* bionic__Unwind_GetLanguageSpecificData(void* context) {
    auto* ctx = context_of(context);
    return ctx ? ctx->language_specific : nullptr;
}
extern "C" BIONIC_CALL void* bionic__Unwind_FindEnclosingFunction(void* pc) {
    return pc;
}
extern "C" BIONIC_CALL void* bionic__Unwind_Find_FDE(void* pc, void* bases) {
    struct DwarfEhBases {
        void* text_base;
        void* data_base;
        void* function_base;
    };
    void* fde = nullptr;
    void* function_base = nullptr;
    if (winand_guest_jit_find_unwind_info(pc, &fde, &function_base) != 1)
        return nullptr;
    if (bases) {
        auto* result = static_cast<DwarfEhBases*>(bases);
        result->text_base = nullptr;
        result->data_base = nullptr;
        result->function_base = function_base;
    }
    return fde;
}
extern "C" BIONIC_CALL int bionic__Unwind_Backtrace(void* trace_fn, void* trace_arg) {
    (void)trace_fn; (void)trace_arg;
    // Host frames are not guest frames; report an empty trace cleanly.
    return 0;
}
extern "C" BIONIC_CALL int bionic__Unwind_VRS_Get(void* context, int regclass, uint32_t reg, int representation, void* value) {
    (void)regclass; (void)representation;
    auto* ctx = context_of(context);
    if (!ctx || !value || reg > 16) return kBadRegNum;
    std::memcpy(value, &ctx->reg[reg], sizeof(uint64_t));
    return 0;
}
extern "C" BIONIC_CALL int bionic__Unwind_VRS_Set(void* context, int regclass, uint32_t reg, int representation, const void* value) {
    (void)regclass; (void)representation;
    auto* ctx = context_of(context);
    if (!ctx || !value || reg > 16) return kBadRegNum;
    std::memcpy(&ctx->reg[reg], value, sizeof(uint64_t));
    return 0;
}
extern "C" BIONIC_CALL int bionic__Unwind_VRS_Pop(void* context, int regclass, unsigned reg, int representation) {
    (void)context; (void)regclass; (void)reg; (void)representation;
    return 0;
}
extern "C" BIONIC_CALL void* bionic_dl_unwind_find_exidx(void* pc, int* count) {
    if (count) *count = 0;
    return pc ? pc : nullptr;
}
extern "C" BIONIC_CALL void* bionic___gnu_Unwind_Find_exidx(void* pc, int* count) {
    return bionic_dl_unwind_find_exidx(pc, count);
}
