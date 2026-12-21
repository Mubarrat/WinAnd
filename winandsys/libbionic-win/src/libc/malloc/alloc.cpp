#include "libc/bionic/malloc.h"
#include "libc/guest_callback.h"

#include <malloc.h>
#include <atomic>
#include <bit>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <map>
#include <mutex>
#include <new>

#include "libc/errno.h"
#include "libc/stdio.h"

namespace {

constexpr size_t maximum = static_cast<size_t>((std::numeric_limits<ptrdiff_t>::max)());
std::recursive_mutex heap_mutex;
std::map<void*, size_t> allocations;
std::atomic<size_t> live_bytes{0};
std::atomic<size_t> peak_bytes{0};

void account_allocation(size_t before, size_t after) {
    if (after <= before) {
        live_bytes.fetch_sub(before - after, std::memory_order_relaxed);
        return;
    }
    const size_t grown = after - before;
    const size_t current = live_bytes.fetch_add(grown, std::memory_order_relaxed) + grown;
    size_t peak = peak_bytes.load(std::memory_order_relaxed);
    while (peak < current &&
           !peak_bytes.compare_exchange_weak(peak, current, std::memory_order_relaxed)) {}
}

void* account_new(void* pointer, size_t alignment = 0) {
    if (!pointer) return nullptr;
    try {
        allocations.emplace(pointer, alignment);
    } catch (const std::bad_alloc&) {
        if (alignment) _aligned_free(pointer);
        else std::free(pointer);
        return nullptr;
    }
    account_allocation(0, alignment ? _aligned_msize(pointer, alignment, 0) : _msize(pointer));
    return pointer;
}

bool overflow(size_t count, size_t size) {
    return size && count > maximum / size;
}

void* allocation(void* pointer) {
    if (!pointer) errno = 12;
    return pointer;
}

void* allocate_aligned(size_t alignment, size_t size) {
    std::lock_guard lock(heap_mutex);
    if (size > maximum || alignment > maximum) return nullptr;
    if (alignment <= alignof(std::max_align_t)) return account_new(std::malloc(size ? size : 1));
    void* pointer = _aligned_malloc(size ? size : 1, alignment);
    return account_new(pointer, alignment);
}

} // namespace

int mallopt(int option, int) {
    switch (option) {
    case M_PURGE:
    case M_PURGE_ALL:
    case M_PURGE_FAST: {
        const int saved = *_errno();
        const int status = _heapmin();
        *_errno() = saved;
        if (status == 0) return 1;
        errno = 5;
        return 0;
    }
    default:
        errno = 95;
        return 0;
    }
}

bool android_mallopt(int opcode, void* argument, size_t size) {
    if (opcode != M_GET_PROCESS_PROFILEABLE && opcode != M_MEMTAG_STACK_IS_ON) {
        errno = 95;
        return false;
    }
    if (!argument || size != sizeof(bool)) {
        errno = 22;
        return false;
    }
    // The x86-64 guest has neither an Android profiling backend nor tagged stacks.
    *static_cast<bool*>(argument) = false;
    return true;
}

void* bionic_malloc(size_t size) {
    std::lock_guard lock(heap_mutex);
    if (size > maximum) return allocation(nullptr);
    return allocation(account_new(std::malloc(size ? size : 1)));
}

void* bionic_calloc(size_t count, size_t size) {
    std::lock_guard lock(heap_mutex);
    if (overflow(count, size)) return allocation(nullptr);
    return allocation(account_new(count && size ? std::calloc(count, size) : std::calloc(1, 1)));
}

void* bionic_realloc(void* pointer, size_t size) {
    if (size > maximum) return allocation(nullptr);
    if (!pointer) return bionic_malloc(size);
    if (!size) {
        bionic_free(pointer);
        return nullptr;
    }
    std::lock_guard lock(heap_mutex);
    const auto entry = allocations.find(pointer);
    const size_t alignment = entry == allocations.end() ? 0 : entry->second;
    const size_t previous = alignment ? _aligned_msize(pointer, alignment, 0) : _msize(pointer);
    auto* resized = alignment ? _aligned_realloc(pointer, size, alignment) : std::realloc(pointer, size);
    if (resized && entry != allocations.end()) {
        account_allocation(previous, alignment ? _aligned_msize(resized, alignment, 0) : _msize(resized));
        if (resized != pointer) {
            auto node = allocations.extract(entry);
            node.key() = resized;
            allocations.insert(std::move(node));
        }
    }
    return allocation(resized);
}

void bionic_free(void* pointer) {
    if (!pointer) return;
    size_t alignment = 0;
    std::lock_guard lock(heap_mutex);
    const auto entry = allocations.find(pointer);
    if (entry != allocations.end()) {
        alignment = entry->second;
        account_allocation(alignment ? _aligned_msize(pointer, alignment, 0) : _msize(pointer), 0);
        allocations.erase(entry);
    }
    if (alignment) _aligned_free(pointer);
    else std::free(pointer);
}

void* reallocarray(void* pointer, size_t count, size_t size) {
    if (overflow(count, size)) return allocation(nullptr);
    return bionic_realloc(pointer, count * size);
}

size_t malloc_usable_size(const void* pointer) {
    if (!pointer) return 0;
    auto* raw = const_cast<void*>(pointer);
    std::lock_guard lock(heap_mutex);
    const auto entry = allocations.find(raw);
    if (entry != allocations.end() && entry->second) return _aligned_msize(raw, entry->second, 0);
    return _msize(raw);
}

void malloc_disable() { heap_mutex.lock(); }
void malloc_enable() { heap_mutex.unlock(); }

int64_t malloc_backtrace(void*, uintptr_t*, size_t) {
    return 0; // Allocation-origin tracing is disabled, as in stock Bionic without malloc_debug.
}

int malloc_iterate(uintptr_t base, size_t size, bionic_malloc_iterate_callback callback, void* argument) {
    if (!callback || size > UINTPTR_MAX - base) {
        errno = 22;
        return -1;
    }
    const std::lock_guard lock(heap_mutex);
    const auto end = base + size;
    for (auto entry = allocations.lower_bound(reinterpret_cast<void*>(base));
         entry != allocations.end() && reinterpret_cast<uintptr_t>(entry->first) < end;) {
        const auto [pointer, alignment] = *entry;
        const size_t bytes = alignment ? _aligned_msize(pointer, alignment, 0) : _msize(pointer);
        if (!winand_invoke_guest_callback(callback,
                reinterpret_cast<uintptr_t>(pointer), bytes, argument)) {
            errno = 14;
            return -1;
        }
        entry = allocations.upper_bound(pointer);
    }
    return 0;
}

static_assert(sizeof(struct mallinfo) == 80 && alignof(struct mallinfo) == 8);
static_assert(sizeof(struct mallinfo2) == sizeof(struct mallinfo));

struct mallinfo mallinfo(void) {
    struct mallinfo info{};
    info.uordblks = live_bytes.load(std::memory_order_relaxed);
    info.usmblks = peak_bytes.load(std::memory_order_relaxed);
    if (info.usmblks < info.uordblks) info.usmblks = info.uordblks;
    return info;
}

struct mallinfo2 mallinfo2(void) {
    const auto info = mallinfo();
    struct mallinfo2 result{};
    result.uordblks = info.uordblks;
    result.usmblks = info.usmblks;
    return result;
}

int malloc_info(int options, bionic_stream* stream) {
    if (options || !stream) {
        errno = 22;
        return -1;
    }
    size_t count;
    struct mallinfo info;
    {
        const std::lock_guard lock(heap_mutex);
        count = allocations.size();
        info = mallinfo();
    }
    char report[256];
    const int length = std::snprintf(report, sizeof(report),
        "<malloc version=\"winand-1\"><heap nr=\"0\">"
        "<allocated>%zu</allocated><allocations>%zu</allocations>"
        "<peak-allocated>%zu</peak-allocated></heap></malloc>\n",
        info.uordblks, count, info.usmblks);
    if (length < 0 || static_cast<size_t>(length) >= sizeof(report)) {
        errno = 75;
        return -1;
    }
    return bionic_fputs(report, stream) == 0 ? 0 : -1;
}

int posix_memalign(void** output, size_t alignment, size_t size) {
    if (!output || alignment < sizeof(void*) || !std::has_single_bit(alignment)) return 22;
    auto* pointer = allocate_aligned(alignment, size);
    if (!pointer) return 12;
    *output = pointer;
    return 0;
}

void* bionic_aligned_alloc(size_t alignment, size_t size) {
    if (!std::has_single_bit(alignment) || size % alignment) {
        errno = 22;
        return nullptr;
    }
    return allocation(allocate_aligned(alignment, size));
}

void* memalign(size_t alignment, size_t size) {
    if (!std::has_single_bit(alignment)) {
        errno = 22;
        return nullptr;
    }
    return allocation(allocate_aligned(alignment, size));
}
