#include "libc/malloc.h"

#include <malloc.h>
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

bool overflow(size_t count, size_t size) {
    return size && count > maximum / size;
}

void* allocation(void* pointer) {
    if (!pointer) errno = 12;
    return pointer;
}

void* allocate_aligned(size_t alignment, size_t size) {
    if (size > maximum || alignment > maximum) return nullptr;
    if (alignment <= alignof(std::max_align_t)) return std::malloc(size ? size : 1);
    void* pointer = _aligned_malloc(size ? size : 1, alignment);
    if (!pointer) return nullptr;
    try {
        std::lock_guard lock(aligned_mutex);
        aligned_allocations.emplace(pointer, alignment);
        return pointer;
    } catch (const std::bad_alloc&) {
        _aligned_free(pointer);
        return nullptr;
    }
}

} // namespace

void* bionic_malloc(size_t size) {
    if (size > maximum) return allocation(nullptr);
    return allocation(std::malloc(size ? size : 1));
}

void* bionic_calloc(size_t count, size_t size) {
    if (overflow(count, size)) return allocation(nullptr);
    return allocation(count && size ? std::calloc(count, size) : std::calloc(1, 1));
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
            auto* resized = _aligned_realloc(pointer, size, entry->second);
            if (resized && resized != pointer) {
                auto node = aligned_allocations.extract(entry);
                node.key() = resized;
                aligned_allocations.insert(std::move(node));
            }
            return allocation(resized);
        }
    }
    return allocation(std::realloc(pointer, size));
}

void bionic_free(void* pointer) {
    if (!pointer) return;
    bool aligned;
    {
        std::lock_guard lock(aligned_mutex);
        aligned = aligned_allocations.erase(pointer) != 0;
    }
    if (aligned) _aligned_free(pointer);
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
