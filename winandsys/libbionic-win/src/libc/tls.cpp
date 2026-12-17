#include "libc/tls.h"
#include "libc/link.h"
#include "libc/sys/random.h"
#include "libc/stdlib.h"
#include "libdl/image_lifetime.h"
#include "winand/guest_thread_state.h"

#include <Windows.h>
#include <intrin.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <new>
#include <string_view>
#include <vector>
#include "libc/errno.h"

extern "C" unsigned long _tls_index;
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
constexpr uint32_t kLastGuestFsOffset = static_cast<uint32_t>(art_thread_base_slot * 8);
static_assert(art_thread_base_slot * sizeof(uintptr_t) == 88);
alignas(16) thread_local uintptr_t guest_slots[art_thread_base_slot + 1]{};
thread_local unsigned guest_fs_depth;
thread_local unsigned guest_gs_translation_depth;
// ---------------------------------------------------------------------------
// WUGE TEB anchor (phase 1)
//
// One TlsAlloc index in the Windows TEB points at this thread's
// GuestThreadState. The documented baseline is TlsGetValue; the direct
// GS:[0x1480 + index*8] read of the inline TEB TLS slots is an optional fast
// path that is enabled ONLY when all of the following hold:
//   * the allocated index is inside the 64 inline slots [0,64),
//   * a runtime probe proves the direct read returns exactly what
//     TlsGetValue returns, for both a sentinel value and nullptr round-trips,
//   * the process is not running under an environment that forbids it
//     (WINAND_DISABLE_TEB_ANCHOR_FAST_PATH=1 forces the API path).
// Failure of any check falls back to TlsGetValue permanently for the process.
// The TEB layout is an implementation detail of the current Windows build,
// never an ABI; the probe is the correctness boundary.
// ---------------------------------------------------------------------------
constexpr unsigned long kTebInlineTlsOffset = 0x1480;
constexpr unsigned long kTebInlineTlsSlots = 64;

unsigned long guest_anchor_index = TLS_OUT_OF_INDEXES;
bool guest_anchor_fast_path = false;
std::once_flag guest_anchor_once;
constexpr size_t kGuestTlsSlotCount = art_thread_base_slot + 1;
std::array<unsigned long, kGuestTlsSlotCount> guest_tls_slot_indexes = [] {
    std::array<unsigned long, kGuestTlsSlotCount> indexes{};
    indexes.fill(TLS_OUT_OF_INDEXES);
    return indexes;
}();
std::array<bool, kGuestTlsSlotCount> guest_tls_slot_fast_path{};
std::array<std::once_flag, kGuestTlsSlotCount> guest_tls_slot_once{};

void probe_guest_anchor() noexcept {
    guest_anchor_index = ::TlsAlloc();
    if (guest_anchor_index == TLS_OUT_OF_INDEXES) return;
    if (::TlsSetValue(guest_anchor_index, reinterpret_cast<LPVOID>(uintptr_t{0xC0FFEE}))) {
        wchar_t opt[2]{};
        const bool disabled =
            ::GetEnvironmentVariableW(L"WINAND_DISABLE_TEB_ANCHOR_FAST_PATH", opt, 2) == 1 &&
            opt[0] == L'1';
        if (!disabled && guest_anchor_index < kTebInlineTlsSlots) {
            const auto direct = __readgsqword(kTebInlineTlsOffset + guest_anchor_index * 8);
            const auto api = reinterpret_cast<uintptr_t>(::TlsGetValue(guest_anchor_index));
            if (direct == uintptr_t{0xC0FFEE} && api == direct) guest_anchor_fast_path = true;
        }
        ::TlsSetValue(guest_anchor_index, nullptr);
    }
}

winand_guest_thread_state* guest_anchor_read() noexcept {
    std::call_once(guest_anchor_once, probe_guest_anchor);
    if (guest_anchor_index == TLS_OUT_OF_INDEXES) return nullptr;
    if (guest_anchor_fast_path) {
        return reinterpret_cast<winand_guest_thread_state*>(
            __readgsqword(kTebInlineTlsOffset + guest_anchor_index * 8));
    }
    return reinterpret_cast<winand_guest_thread_state*>(::TlsGetValue(guest_anchor_index));
}

bool guest_anchor_write(winand_guest_thread_state* state) noexcept {
    std::call_once(guest_anchor_once, probe_guest_anchor);
    if (guest_anchor_index == TLS_OUT_OF_INDEXES) return false;
    return ::TlsSetValue(guest_anchor_index, state) != FALSE;
}

void probe_guest_tls_slot(size_t slot) noexcept {
    const auto index = ::TlsAlloc();
    guest_tls_slot_indexes[slot] = index;
    if (index == TLS_OUT_OF_INDEXES) return;
    const uintptr_t sentinel = 0xA17A17 + slot;
    if (!::TlsSetValue(index, reinterpret_cast<LPVOID>(sentinel))) return;
    wchar_t opt[2]{};
    const bool disabled =
        ::GetEnvironmentVariableW(L"WINAND_DISABLE_TEB_ANCHOR_FAST_PATH", opt, 2) == 1 &&
        opt[0] == L'1';
    if (!disabled && index < kTebInlineTlsSlots) {
        const auto direct = __readgsqword(kTebInlineTlsOffset + index * sizeof(uintptr_t));
        const auto api = reinterpret_cast<uintptr_t>(::TlsGetValue(index));
        guest_tls_slot_fast_path[slot] = direct == sentinel && api == direct;
    }
    (void)::TlsSetValue(index, nullptr);
}

void guest_tls_slot_write(size_t slot, uintptr_t value) noexcept {
    std::call_once(guest_tls_slot_once[slot], probe_guest_tls_slot, slot);
    const auto index = guest_tls_slot_indexes[slot];
    if (index != TLS_OUT_OF_INDEXES)
        (void)::TlsSetValue(index, reinterpret_cast<LPVOID>(value));
}

void sync_guest_tls_slots_to_teb() noexcept {
    for (size_t slot = 0; slot < kGuestTlsSlotCount; ++slot) {
        std::call_once(guest_tls_slot_once[slot], probe_guest_tls_slot, slot);
        const auto index = guest_tls_slot_indexes[slot];
        if (index != TLS_OUT_OF_INDEXES)
            (void)::TlsSetValue(index, reinterpret_cast<LPVOID>(guest_slots[slot]));
    }
}

} // namespace

int winand_enter_guest_fs(uintptr_t* previous) {
    if (!previous) return -1;
    auto* state = winand_guest_thread_state_current();
    if (!state) return -1;
    if (!guest_slots[0]) {
        if (!guest_slots[5]) {
            uintptr_t guard = 0;
            if (getrandom(&guard, sizeof(guard), 0) != sizeof(guard)) return -1;
            guest_slots[5] = guard & ~uintptr_t{0xff};
            guest_tls_slot_write(5, guest_slots[5]);
        }
        guest_slots[0] = reinterpret_cast<uintptr_t>(guest_slots);
        guest_tls_slot_write(0, guest_slots[0]);
    }
    sync_guest_tls_slots_to_teb();
    state->guest_fs_base = guest_slots[0];
    state->guest_gs_base = guest_slots[art_thread_base_slot];
    state->bionic_tcb = reinterpret_cast<void*>(guest_slots[0]);
    state->dtv = reinterpret_cast<void*>(guest_slots[8]);
    *previous = 0;
    ++guest_fs_depth;
    return 0;
}

void android_reset_stack_guards() {
    uintptr_t guard = 0;
    if (getrandom(&guard, sizeof(guard), 0) != sizeof(guard)) bionic_abort();
    guest_slots[5] = guard & ~uintptr_t{0xff};
    guest_tls_slot_write(5, guest_slots[5]);
}

void winand_leave_guest_fs(uintptr_t previous) {
    (void)previous;
    if (guest_fs_depth) --guest_fs_depth;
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

// --- WUGE anchor exports ----------------------------------------------------

winand_guest_thread_state* winand_guest_thread_state_peek(void) {
    return guest_anchor_read();
}

winand_guest_thread_state* winand_guest_thread_state_current(void) {
    if (auto* state = guest_anchor_read()) return state;
    auto* state = new (std::nothrow) winand_guest_thread_state{};
    if (!state) return nullptr;
    state->host_tid = ::GetCurrentThreadId();
    state->guest_fs_base = reinterpret_cast<uintptr_t>(guest_slots);
    state->guest_gs_base = guest_slots[art_thread_base_slot];
    state->bionic_tcb = guest_slots[0] ? guest_slots : nullptr;
    if (!guest_anchor_write(state)) {
        delete state;
        return nullptr;
    }
    return state;
}

uint64_t winand_guest_thread_state_fs_generation(void) {
    auto* state = guest_anchor_read();
    return state ? state->guest_fs_generation : 0;
}

uint64_t winand_guest_thread_state_gs_generation(void) {
    auto* state = guest_anchor_read();
    return state ? state->guest_gs_generation : 0;
}

bool winand_guest_thread_anchor_fast_path(void) {
    std::call_once(guest_anchor_once, probe_guest_anchor);
    return guest_anchor_fast_path;
}

unsigned long winand_guest_thread_anchor_index(void) {
    std::call_once(guest_anchor_once, probe_guest_anchor);
    return guest_anchor_index;
}

void winand_set_guest_fs_base(uintptr_t base) {
    guest_slots[0] = base;
    guest_tls_slot_write(0, base);
    if (auto* state = winand_guest_thread_state_current()) {
        state->guest_fs_base = base;
        state->bionic_tcb = reinterpret_cast<void*>(base);
        ++state->guest_fs_generation;
    }
}

void winand_set_guest_gs_base(uintptr_t base) {
    guest_slots[art_thread_base_slot] = base;
    guest_tls_slot_write(art_thread_base_slot, base);
    if (auto* state = winand_guest_thread_state_current()) {
        state->guest_gs_base = base;
        ++state->guest_gs_generation;
    }
}

uint32_t winand_guest_fs_slot_teb_displacement(uint32_t guest_offset) {
    if (guest_offset % sizeof(uintptr_t) || guest_offset > kLastGuestFsOffset) return 0;
    const size_t slot = guest_offset / sizeof(uintptr_t);
    std::call_once(guest_tls_slot_once[slot], probe_guest_tls_slot, slot);
    if (!guest_tls_slot_fast_path[slot]) return 0;
    guest_tls_slot_write(slot, guest_slots[slot]);
    const auto index = guest_tls_slot_indexes[slot];
    const auto displacement = kTebInlineTlsOffset + index * sizeof(uintptr_t);
    if (displacement > UINT32_MAX ||
        __readgsqword(displacement) != guest_slots[slot] ||
        reinterpret_cast<uintptr_t>(::TlsGetValue(index)) != guest_slots[slot])
        return 0;
    return static_cast<uint32_t>(displacement);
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
                winand_set_guest_fs_base(argument);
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
                winand_set_guest_gs_base(argument);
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
    // GuestThreadState is allocated lazily for every host thread and stored
    // in a process-wide TlsAlloc slot. Windows clears the slot at thread exit,
    // but does not own or free the pointed-to object. Clear the anchor before
    // deleting so repeated cleanup and later peek calls remain safe.
    if (auto* state = guest_anchor_read(); state && guest_anchor_write(nullptr))
        delete state;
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
