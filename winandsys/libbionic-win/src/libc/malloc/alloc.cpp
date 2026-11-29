#include "libc/bionic/malloc.h"

#include <malloc.h>
#include <atomic>
#include <bit>
#include <cstdlib>
#include <limits>
#include <map>
#include <mutex>
#include <new>

#include "libc/errno.h"

namespace {

constexpr size_t maximum = static_cast<size_t>((std::numeric_limits<ptrdiff_t>::max)());
std::mutex aligned_mutex;
std::map<void*, size_t> aligned_allocations;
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
    if (pointer) account_allocation(0, alignment ? _aligned_msize(pointer, alignment, 0) : _msize(pointer));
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
    if (size > maximum || alignment > maximum) return nullptr;
    if (alignment <= alignof(std::max_align_t)) return account_new(std::malloc(size ? size : 1));
    void* pointer = _aligned_malloc(size ? size : 1, alignment);
    if (!pointer) return nullptr;
    try {
        std::lock_guard lock(aligned_mutex);
        aligned_allocations.emplace(pointer, alignment);
        return account_new(pointer, alignment);
    } catch (const std::bad_alloc&) {
        _aligned_free(pointer);
        return nullptr;
    }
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
    if (size > maximum) return allocation(nullptr);
    return allocation(account_new(std::malloc(size ? size : 1)));
}

void* bionic_calloc(size_t count, size_t size) {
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
    {
        std::lock_guard lock(aligned_mutex);
        const auto entry = aligned_allocations.find(pointer);
        if (entry != aligned_allocations.end()) {
            const size_t alignment = entry->second;
            const size_t previous = _aligned_msize(pointer, alignment, 0);
            auto* resized = _aligned_realloc(pointer, size, alignment);
            if (resized) account_allocation(previous, _aligned_msize(resized, alignment, 0));
            if (resized && resized != pointer) {
                auto node = aligned_allocations.extract(entry);
                node.key() = resized;
                aligned_allocations.insert(std::move(node));
            }
            return allocation(resized);
        }
    }
    const size_t previous = _msize(pointer);
    auto* resized = std::realloc(pointer, size);
    if (resized) account_allocation(previous, _msize(resized));
    return allocation(resized);
}

void bionic_free(void* pointer) {
    if (!pointer) return;
    size_t alignment = 0;
    {
        std::lock_guard lock(aligned_mutex);
        const auto entry = aligned_allocations.find(pointer);
        if (entry != aligned_allocations.end()) {
            alignment = entry->second;
            aligned_allocations.erase(entry);
        }
    }
    account_allocation(alignment ? _aligned_msize(pointer, alignment, 0) : _msize(pointer), 0);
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
    std::lock_guard lock(aligned_mutex);
    const auto entry = aligned_allocations.find(raw);
    if (entry != aligned_allocations.end()) return _aligned_msize(raw, entry->second, 0);
    return _msize(raw);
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
