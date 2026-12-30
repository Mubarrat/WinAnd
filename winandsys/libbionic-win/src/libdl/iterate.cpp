#include "libc/link.h"
#include "libc/guest_callback.h"
#include "libc/tls.h"
#include "libc/stdlib.h"
#include "winand/mapped_image.h"
#include "image_lifetime.h"

#include <Windows.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <memory>
#include <map>
#include <mutex>
#include <new>
#include <string>
#include <unordered_set>
#include <unordered_map>
#include <vector>

namespace {

struct Image {
    uintptr_t base;
    std::string path;
    std::vector<Elf64_Phdr> headers;
    uint64_t tls_module;
    void* cfi_check;
    bool owns_mapping = false;
    struct GuestFunction {
        uintptr_t begin;
        size_t size;
        winand_guest_image_code_preparer preparer;
        winand_guest_image_callback_dispatcher dispatcher;
    };
    mutable std::map<uintptr_t, GuestFunction> guest_functions;
    mutable std::mutex guest_function_registration_mutex;
    mutable std::unordered_set<uintptr_t> host_functions;

    ~Image();
};

std::recursive_mutex images_mutex;
std::unordered_map<uintptr_t, size_t> host_function_refcounts;
std::vector<std::shared_ptr<const Image>> images;
std::unordered_map<uintptr_t, std::weak_ptr<const Image>> images_by_base;
std::unordered_map<const Image*, std::weak_ptr<const Image>> image_owners;
// Global ordered index for exact registered guest function starts. The old
// lookup walked every loaded ELF image and then performed a per-image tree
// lookup. Framework restore can register a large number of functions, so
// dispatch admission should be O(log N), independent of image count.
std::map<uintptr_t, std::weak_ptr<const Image>> guest_functions_by_entry;
struct GuestCodeRange {
    uintptr_t begin;
    size_t size;
};
std::map<uintptr_t, GuestCodeRange> guest_jit_ranges;

// Shadow-code (thunk) ranges emitted by the ELF loader to implement single
// guest instructions. A fault inside a thunk faults at a host PC that is not
// guest-visible code; mapping it back to the guest site makes diagnostics
// and unwinds report the instruction the guest actually executed.
struct GuestThunkRange {
    uintptr_t begin;
    size_t size;
    uintptr_t guest_pc;
    uintptr_t owner_shadow_begin = 0;
    bool published = true;
};
std::map<uintptr_t, GuestThunkRange> guest_thunk_ranges;
struct GuestShadowRange {
    uintptr_t begin;
    size_t size;
    uintptr_t guest_begin;
    size_t guest_size;
    uint64_t source_object_id;
    uint64_t source_backing_offset;
    uint64_t source_generation;
    std::vector<winand_guest_pc_map_entry> pc_map;
    bool active = false;
};
std::map<uintptr_t, GuestShadowRange>& guest_shadow_ranges() {
    // Shadow owners live in another translation unit and unregister themselves
    // during CRT teardown. Keep the registry alive until process termination
    // so that their destructors never access a map that was already destroyed.
    static auto* ranges = new std::map<uintptr_t, GuestShadowRange>();
    return *ranges;
}
// Ordered interval indexes keep registration and PC lookup logarithmic even
// when framework restore creates roughly 1e5 shadow thunks. Owner indexing
// keeps activation and validation proportional to one image, not all images.
std::unordered_map<uintptr_t, std::vector<uintptr_t>> guest_thunks_by_owner;
unsigned long long loads = 0;
unsigned long long unloads = 0;

const GuestCodeRange* find_guest_jit_range_locked(uintptr_t address) noexcept {
    auto found = guest_jit_ranges.upper_bound(address);
    if (found == guest_jit_ranges.begin()) return nullptr;
    --found;
    const auto& range = found->second;
    return address >= range.begin && address - range.begin < range.size
        ? &range : nullptr;
}

Image::~Image() {
    {
        std::lock_guard lock(images_mutex);
        for (const auto& [entry, _] : guest_functions) {
            const auto indexed = guest_functions_by_entry.find(entry);
            if (indexed != guest_functions_by_entry.end() && indexed->second.expired())
                guest_functions_by_entry.erase(indexed);
        }
        for (const auto address : host_functions) {
            const auto found = host_function_refcounts.find(address);
            if (found == host_function_refcounts.end()) continue;
            if (--found->second == 0) host_function_refcounts.erase(found);
        }
    }
    if (!owns_mapping) return;
    const auto* address = reinterpret_cast<const void*>(base);
    winand_unregister_image(address);
    if (tls_module) winand_tls_unregister(tls_module);
    VirtualFree(reinterpret_cast<void*>(base), 0, MEM_RELEASE);
}

} // namespace

extern "C" BIONIC_API int winand_register_guest_image_functions(
        const void* image_base, const winand_guest_image_function* functions,
        size_t count) {
    const auto base = reinterpret_cast<uintptr_t>(image_base);
    if (!base || (count && !functions) || count > 1'000'000) return -1;
    if (!count) return 0;

    try {
        std::shared_ptr<const Image> owner;
        {
            std::lock_guard lock(images_mutex);
            const auto image = images_by_base.find(base);
            if (image == images_by_base.end()) return -1;
            owner = image->second.lock();
            if (!owner) {
                images_by_base.erase(image);
                return -1;
            }
        }

        // Serialize registration batches for this image without holding the
        // global image registry lock while the mapping registry snapshots bytes.
        std::lock_guard registration_lock(owner->guest_function_registration_mutex);
        std::map<uintptr_t, Image::GuestFunction> staged;
        std::map<uintptr_t, std::weak_ptr<const Image>> staged_index;
        std::vector<winand_guest_image_code_range> code_ranges;
        code_ranges.reserve(count);

        {
            std::lock_guard lock(images_mutex);
            const auto image = images_by_base.find(base);
            if (image == images_by_base.end() || image->second.lock() != owner)
                return -1;

            for (size_t index = 0; index < count; ++index) {
                const auto& source = functions[index];
                const auto begin = reinterpret_cast<uintptr_t>(source.guest_entry);
                if (!begin || begin < base || !source.code_size ||
                    source.code_size > UINTPTR_MAX - begin ||
                    !source.preparer || !source.dispatcher)
                    return -1;

                const auto offset = begin - base;
                const bool executable = std::ranges::any_of(owner->headers,
                    [&](const auto& header) {
                        return header.p_type == 1 && (header.p_flags & 1) &&
                            offset >= header.p_vaddr &&
                            offset - header.p_vaddr < header.p_memsz &&
                            source.code_size <= header.p_memsz -
                                (offset - header.p_vaddr);
                    });
                if (!executable) return -1;

                const Image::GuestFunction function{
                    begin, source.code_size, source.preparer, source.dispatcher};
                const auto existing = owner->guest_functions.find(begin);
                if (existing != owner->guest_functions.end()) {
                    const auto& registered = existing->second;
                    if (registered.size != function.size ||
                        registered.preparer != function.preparer ||
                        registered.dispatcher != function.dispatcher)
                        return -1;
                } else {
                    const auto [entry, inserted] = staged.emplace(begin, function);
                    if (!inserted && (entry->second.size != function.size ||
                        entry->second.preparer != function.preparer ||
                        entry->second.dispatcher != function.dispatcher))
                        return -1;
                }

                const auto indexed = guest_functions_by_entry.find(begin);
                if (indexed != guest_functions_by_entry.end()) {
                    const auto indexed_owner = indexed->second.lock();
                    if (indexed_owner && indexed_owner != owner) return -1;
                    if (!indexed_owner) guest_functions_by_entry.erase(indexed);
                }
                if (!guest_functions_by_entry.contains(begin))
                    staged_index.emplace(begin, owner);

                code_ranges.push_back({source.guest_entry, source.code_size});
            }
        }

        // The mapping registry snapshots and validates every source range as
        // one transaction. Publish no function lookup entry until that succeeds.
        if (winand_register_guest_image_code_ranges(image_base,
                code_ranges.data(), code_ranges.size()) != 0)
            return -1;

        {
            std::lock_guard lock(images_mutex);
            const auto image = images_by_base.find(base);
            if (image == images_by_base.end() || image->second.lock() != owner)
                return -1;

            // Per-image batches are serialized above. Recheck the process-wide
            // index before merging the staged nodes into both lookup maps.
            for (const auto& [begin, _] : staged) {
                const auto indexed = guest_functions_by_entry.find(begin);
                if (indexed == guest_functions_by_entry.end()) continue;
                const auto indexed_owner = indexed->second.lock();
                if (indexed_owner && indexed_owner != owner) return -1;
                if (!indexed_owner) guest_functions_by_entry.erase(indexed);
            }
            for (const auto& [begin, _] : staged_index) {
                const auto indexed = guest_functions_by_entry.find(begin);
                if (indexed == guest_functions_by_entry.end()) continue;
                const auto indexed_owner = indexed->second.lock();
                if (indexed_owner && indexed_owner != owner) return -1;
                if (!indexed_owner) guest_functions_by_entry.erase(indexed);
            }

            owner->guest_functions.merge(staged);
            guest_functions_by_entry.merge(staged_index);
            if (!staged.empty() || !staged_index.empty()) return -1;
        }
        return 0;
    } catch (const std::bad_alloc&) {
        return -1;
    }
}

extern "C" BIONIC_API int winand_register_guest_image_function(
        const void* image_base, const void* guest_entry, size_t code_size,
        winand_guest_image_code_preparer preparer,
        winand_guest_image_callback_dispatcher dispatcher) {
    const winand_guest_image_function function{
        guest_entry, code_size, preparer, dispatcher};
    return winand_register_guest_image_functions(image_base, &function, 1);
}

extern "C" BIONIC_API int winand_prepare_guest_image_code(const void* guest_entry) {
    const auto entry = reinterpret_cast<uintptr_t>(guest_entry);
    if (!entry) return -1;
    std::shared_ptr<const Image> owner;
    Image::GuestFunction function{};
    {
        std::lock_guard lock(images_mutex);
        auto found = guest_functions_by_entry.upper_bound(entry);
        if (found != guest_functions_by_entry.begin()) {
            --found;
            owner = found->second.lock();
            if (!owner) {
                guest_functions_by_entry.erase(found);
            } else {
                const auto candidate = owner->guest_functions.find(found->first);
                if (candidate != owner->guest_functions.end() &&
                    entry >= candidate->second.begin &&
                    entry - candidate->second.begin < candidate->second.size)
                    function = candidate->second;
                else
                    owner.reset();
            }
        }
    }
    if (!owner) {
        HMODULE module = nullptr;
        char module_path[MAX_PATH]{};
        if (::GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                reinterpret_cast<LPCSTR>(guest_entry), &module) &&
            ::GetModuleFileNameA(module, module_path, MAX_PATH) < MAX_PATH &&
            module_path[0]) {
            const auto offset = entry - reinterpret_cast<uintptr_t>(module);
            std::fprintf(stderr,
                "[WinAnd WUGE] unregistered guest entry %p is in native module %s+0x%llx\n",
                guest_entry, module_path, static_cast<unsigned long long>(offset));
        } else {
            std::fprintf(stderr,
                "[WinAnd WUGE] no registered static ELF code range contains guest entry %p\n",
                guest_entry);
        }
        std::fflush(stderr);
        return -1;
    }
    return function.preparer(reinterpret_cast<const void*>(function.begin),
                             function.size);
}

extern "C" BIONIC_API int winand_dispatch_guest_image_callback(
    const void* image_owner, const void* guest_entry, void* argument) {
    const auto begin = reinterpret_cast<uintptr_t>(guest_entry);
    if (!image_owner || !begin) return -1;
    std::shared_ptr<const Image> owner;
    Image::GuestFunction function{};
    {
        std::lock_guard lock(images_mutex);
        const auto registered_owner = image_owners.find(
            static_cast<const Image*>(image_owner));
        if (registered_owner == image_owners.end()) return -1;
        owner = registered_owner->second.lock();
        if (!owner) {
            image_owners.erase(registered_owner);
            return -1;
        }
        const auto entry = owner->guest_functions.find(begin);
        if (entry == owner->guest_functions.end()) return -1;
        function = entry->second;
    }
    return function.dispatcher(guest_entry, function.size, argument);
}

extern "C" BIONIC_API int winand_register_guest_host_function(
        const void* importing_image_base, const void* host_function) {
    const auto image_base = reinterpret_cast<uintptr_t>(importing_image_base);
    const auto target = reinterpret_cast<uintptr_t>(host_function);
    if (!image_base || !target) return 0;

    MEMORY_BASIC_INFORMATION memory{};
    if (!::VirtualQuery(host_function, &memory, sizeof(memory)) ||
        memory.State != MEM_COMMIT || memory.Type != MEM_IMAGE)
        return 0;
    const DWORD protection = memory.Protect & 0xff;
    if (protection != PAGE_EXECUTE && protection != PAGE_EXECUTE_READ &&
        protection != PAGE_EXECUTE_READWRITE &&
        protection != PAGE_EXECUTE_WRITECOPY)
        return 0;
    if (winand_is_guest_code_range(target, 1)) return 0;

    try {
        std::lock_guard lock(images_mutex);
        const auto indexed = images_by_base.find(image_base);
        if (indexed == images_by_base.end()) return -1;
        const auto owner = indexed->second.lock();
        if (!owner) {
            images_by_base.erase(indexed);
            return -1;
        }
        // Never classify a guest ELF or published JIT address as a host
        // import, even when a resolver returned it through the same callback.
        const auto [registered, inserted] = owner->host_functions.insert(target);
        if (!inserted) return 1;
        try {
            const auto [reference, reference_inserted] =
                host_function_refcounts.try_emplace(target, 0);
            if (reference->second == SIZE_MAX) {
                owner->host_functions.erase(registered);
                if (reference_inserted) host_function_refcounts.erase(reference);
                return -1;
            }
            ++reference->second;
        } catch (...) {
            owner->host_functions.erase(registered);
            throw;
        }
        return 1;
    } catch (const std::bad_alloc&) {
        return -1;
    }
}

extern "C" BIONIC_API bool winand_is_guest_host_function(uintptr_t address) {
    if (!address) return false;
    std::lock_guard lock(images_mutex);
    return host_function_refcounts.contains(address);
}

std::shared_ptr<const void> bionic::pin_elf_image(uintptr_t address) {
    std::lock_guard lock(images_mutex);
    for (const auto& image : images) {
        if (address < image->base) continue;
        const auto offset = address - image->base;
        for (const auto& header : image->headers) {
            if (header.p_type == 1 && offset >= header.p_vaddr &&
                offset - header.p_vaddr < header.p_memsz) return image;
        }
    }
    return {};
}

extern "C" BIONIC_API int winand_describe_guest_address(uintptr_t pc, char* buffer, size_t size) {
    if (!buffer || !size) return -1;
    std::lock_guard lock(images_mutex);
    // Shadow thunk hit: describe the guest site it implements, plus the
    // offset inside the thunk where execution actually faulted.
    auto thunk_it = guest_thunk_ranges.upper_bound(pc);
    if (thunk_it != guest_thunk_ranges.begin()) {
        const auto& thunk = std::prev(thunk_it)->second;
        if (thunk.published && pc >= thunk.begin && pc - thunk.begin < thunk.size) {
            char guest_desc[192]{};
            // Describe the guest PC through the image/JIT paths below by
            // temporarily recursing without the thunk check would loop;
            // inline the image search for the guest PC instead.
            bool described = false;
            if (const auto* range = find_guest_jit_range_locked(thunk.guest_pc)) {
                std::snprintf(guest_desc, sizeof(guest_desc), "jit-cache+0x%llx",
                    static_cast<unsigned long long>(thunk.guest_pc - range->begin));
                described = true;
            }
            if (!described) {
                for (const auto& image : images) {
                    if (thunk.guest_pc < image->base) continue;
                    const auto offset = thunk.guest_pc - image->base;
                    for (const auto& header : image->headers) {
                        if (header.p_type == 1 && (header.p_flags & 1) &&
                            offset >= header.p_vaddr &&
                            offset - header.p_vaddr < header.p_memsz) {
                            std::snprintf(guest_desc, sizeof(guest_desc), "%s+0x%llx",
                                image->path.c_str(),
                                static_cast<unsigned long long>(offset));
                            described = true;
                            break;
                        }
                    }
                    if (described) break;
                }
            }
            if (!described)
                std::snprintf(guest_desc, sizeof(guest_desc), "%#llx",
                    static_cast<unsigned long long>(thunk.guest_pc));
            const int written = std::snprintf(buffer, size, "%s (thunk+0x%llx)", guest_desc,
                static_cast<unsigned long long>(pc - thunk.begin));
            return written > 0 && static_cast<size_t>(written) < size ? written : -1;
        }
    }
    const auto shadow_after = guest_shadow_ranges().upper_bound(pc);
    if (shadow_after != guest_shadow_ranges().begin()) {
        const auto& shadow = std::prev(shadow_after)->second;
        if (shadow.active && pc >= shadow.begin && pc - shadow.begin < shadow.size) {
            const auto offset = pc - shadow.begin;
            const auto guest_pc = shadow.guest_begin + offset;
            const int written = shadow.source_object_id
                ? std::snprintf(buffer, size,
                    "guest-shadow+0x%llx -> %#llx (object=%llu, backing=0x%llx, generation=%llu)",
                    static_cast<unsigned long long>(offset),
                    static_cast<unsigned long long>(guest_pc),
                    static_cast<unsigned long long>(shadow.source_object_id),
                    static_cast<unsigned long long>(shadow.source_backing_offset + offset),
                    static_cast<unsigned long long>(shadow.source_generation))
                : std::snprintf(buffer, size, "guest-shadow+0x%llx -> %#llx",
                    static_cast<unsigned long long>(offset),
                    static_cast<unsigned long long>(guest_pc));
            return written > 0 && static_cast<size_t>(written) < size ? written : -1;
        }
    }
    if (const auto* range = find_guest_jit_range_locked(pc)) {
        const int written = std::snprintf(buffer, size, "jit-cache+0x%llx",
            static_cast<unsigned long long>(pc - range->begin));
        return written > 0 && static_cast<size_t>(written) < size ? written : -1;
    }
    for (const auto& image : images) {
        if (pc < image->base) continue;
        const auto offset = pc - image->base;
        for (const auto& header : image->headers) {
            if (header.p_type == 1 && (header.p_flags & 1) &&
                offset >= header.p_vaddr && offset - header.p_vaddr < header.p_memsz) {
                const int written = std::snprintf(buffer, size, "%s+0x%llx",
                    image->path.c_str(),
                    static_cast<unsigned long long>(offset - header.p_vaddr + header.p_vaddr));
                return written > 0 && static_cast<size_t>(written) < size ? written : -1;
            }
        }
    }
    return -1;
}

extern "C" BIONIC_API bool winand_is_guest_code_range(uintptr_t pc, size_t length) {
    std::lock_guard lock(images_mutex);
    const auto shadow_after = guest_shadow_ranges().upper_bound(pc);
    if (shadow_after != guest_shadow_ranges().begin()) {
        const auto& shadow = std::prev(shadow_after)->second;
        if (shadow.active && pc >= shadow.begin && pc - shadow.begin < shadow.size &&
            length <= shadow.size - (pc - shadow.begin))
            return true;
    }
    if (const auto* range = find_guest_jit_range_locked(pc);
        range && length <= range->size - (pc - range->begin))
        return true;
    for (const auto& image : images) {
        if (pc < image->base) continue;
        const auto offset = pc - image->base;
        for (const auto& header : image->headers) {
            if (header.p_type == 1 && (header.p_flags & 1) &&
                offset >= header.p_vaddr && offset - header.p_vaddr < header.p_memsz &&
                length <= header.p_memsz - (offset - header.p_vaddr))
                return true;
        }
    }
    return false;
}

extern "C" BIONIC_API int winand_register_guest_jit_code_range(const void* begin, size_t size) {
    const auto address = reinterpret_cast<uintptr_t>(begin);
    if (!address || !size || size > UINTPTR_MAX - address) return -1;
    try {
        std::lock_guard lock(images_mutex);
        const auto end = address + size;
        const auto next = guest_jit_ranges.lower_bound(address);
        if (next != guest_jit_ranges.end() && next->second.begin < end) return -1;
        if (next != guest_jit_ranges.begin()) {
            const auto previous = std::prev(next);
            if (previous->second.size > UINTPTR_MAX - previous->second.begin ||
                previous->second.begin + previous->second.size > address)
                return -1;
        }
        return guest_jit_ranges.emplace(address, GuestCodeRange{address, size}).second
            ? 0 : -1;
    } catch (const std::bad_alloc&) {
        return -1;
    }
}

extern "C" BIONIC_API void winand_unregister_guest_jit_code_range(const void* begin, size_t size) {
    const auto address = reinterpret_cast<uintptr_t>(begin);
    std::lock_guard lock(images_mutex);
    const auto range = guest_jit_ranges.find(address);
    if (range != guest_jit_ranges.end() && range->second.size == size)
        guest_jit_ranges.erase(range);
}

extern "C" BIONIC_API int winand_register_guest_thunk_range(const void* begin, size_t size,
                                                             uintptr_t guest_pc) {
    const auto address = reinterpret_cast<uintptr_t>(begin);
    if (!address || !size || size > UINTPTR_MAX - address) return -1;
    try {
        std::lock_guard lock(images_mutex);
        const auto shadow_next = guest_shadow_ranges().lower_bound(address);
        if (shadow_next != guest_shadow_ranges().end() &&
            shadow_next->first < address + size) return -1;
        if (shadow_next != guest_shadow_ranges().begin()) {
            const auto previous = std::prev(shadow_next);
            if (previous->first + previous->second.size > address) return -1;
        }
        const auto next = guest_thunk_ranges.lower_bound(address);
        if (next != guest_thunk_ranges.end() && next->first < address + size) return -1;
        if (next != guest_thunk_ranges.begin()) {
            const auto previous = std::prev(next);
            if (previous->first + previous->second.size > address) return -1;
        }
        return guest_thunk_ranges.emplace(address,
            GuestThunkRange{address, size, guest_pc, 0, true}).second ? 0 : -1;
    } catch (const std::bad_alloc&) {
        return -1;
    }
}

extern "C" BIONIC_API int winand_register_guest_shadow_thunk_range(
        const void* begin, size_t size, uintptr_t guest_pc,
        const void* owner_shadow_begin) {
    const auto address = reinterpret_cast<uintptr_t>(begin);
    const auto owner = reinterpret_cast<uintptr_t>(owner_shadow_begin);
    if (!address || !size || size > UINTPTR_MAX - address || !guest_pc || !owner)
        return -1;
    try {
        std::lock_guard lock(images_mutex);
        if (guest_shadow_ranges().contains(owner)) return -1;
        const auto shadow_next = guest_shadow_ranges().lower_bound(address);
        if (shadow_next != guest_shadow_ranges().end() &&
            shadow_next->first < address + size) return -1;
        if (shadow_next != guest_shadow_ranges().begin()) {
            const auto previous = std::prev(shadow_next);
            if (previous->first + previous->second.size > address) return -1;
        }
        const auto next = guest_thunk_ranges.lower_bound(address);
        if (next != guest_thunk_ranges.end() && next->first < address + size) return -1;
        if (next != guest_thunk_ranges.begin()) {
            const auto previous = std::prev(next);
            if (previous->first + previous->second.size > address) return -1;
        }
        const auto [entry, inserted] = guest_thunk_ranges.emplace(address,
            GuestThunkRange{address, size, guest_pc, owner, false});
        (void)entry;
        if (!inserted) return -1;
        try {
            guest_thunks_by_owner[owner].push_back(address);
        } catch (...) {
            guest_thunk_ranges.erase(address);
            throw;
        }
        return 0;
    } catch (const std::bad_alloc&) {
        return -1;
    }
}

extern "C" BIONIC_API bool winand_is_guest_shadow_thunk_for_owner(
        uintptr_t pc, const void* owner_shadow_begin) {
    const auto owner = reinterpret_cast<uintptr_t>(owner_shadow_begin);
    if (!pc || !owner) return false;
    std::lock_guard lock(images_mutex);
    auto thunk = guest_thunk_ranges.upper_bound(pc);
    if (thunk == guest_thunk_ranges.begin()) return false;
    const auto& candidate = std::prev(thunk)->second;
    return candidate.published && candidate.owner_shadow_begin == owner &&
        pc >= candidate.begin && pc - candidate.begin < candidate.size;
}

extern "C" BIONIC_API bool winand_guest_shadow_thunk_registered_for_owner(
        uintptr_t pc, const void* owner_shadow_begin) {
    const auto owner = reinterpret_cast<uintptr_t>(owner_shadow_begin);
    if (!pc || !owner) return false;
    std::lock_guard lock(images_mutex);
    auto thunk = guest_thunk_ranges.upper_bound(pc);
    if (thunk == guest_thunk_ranges.begin()) return false;
    const auto& candidate = std::prev(thunk)->second;
    return candidate.owner_shadow_begin == owner &&
        pc >= candidate.begin && pc - candidate.begin < candidate.size;
}

extern "C" BIONIC_API void winand_unregister_guest_thunk_range(const void* begin, size_t size) {
    const auto address = reinterpret_cast<uintptr_t>(begin);
    std::lock_guard lock(images_mutex);
    const auto range = guest_thunk_ranges.find(address);
    if (range != guest_thunk_ranges.end() && range->second.size == size) {
        const auto owner = range->second.owner_shadow_begin;
        guest_thunk_ranges.erase(range);
        if (owner) {
            const auto owned = guest_thunks_by_owner.find(owner);
            if (owned != guest_thunks_by_owner.end()) {
                std::erase(owned->second, address);
                if (owned->second.empty()) guest_thunks_by_owner.erase(owned);
            }
        }
    }
}

extern "C" BIONIC_API int winand_register_guest_shadow_range(
        const void* translated_begin, size_t size, uintptr_t guest_begin,
        uint64_t source_object_id, uint64_t source_backing_offset,
        uint64_t source_generation) {
    const winand_guest_pc_map_entry identity{0, size, 0, size, 1, 0};
    return winand_register_guest_shadow_range_mapped(translated_begin, size,
        guest_begin, size, source_object_id, source_backing_offset,
        source_generation, &identity, 1);
}

extern "C" BIONIC_API int winand_register_guest_shadow_range_mapped(
        const void* translated_begin, size_t translated_size,
        uintptr_t guest_begin, size_t guest_size,
        uint64_t source_object_id, uint64_t source_backing_offset,
        uint64_t source_generation, const winand_guest_pc_map_entry* pc_map,
        size_t pc_map_count) {
    const auto begin = reinterpret_cast<uintptr_t>(translated_begin);
    if (!begin || !translated_size || translated_size > UINTPTR_MAX - begin ||
        !guest_begin || !guest_size || guest_size > UINTPTR_MAX - guest_begin ||
        ((source_object_id == 0) != (source_generation == 0)) ||
        (source_object_id && guest_size > UINT64_MAX - source_backing_offset) ||
        (!source_object_id && source_backing_offset) || !pc_map || !pc_map_count)
        return -1;
    try {
        std::vector<winand_guest_pc_map_entry> copied_map(pc_map, pc_map + pc_map_count);
        size_t shadow_covered = 0;
        size_t guest_covered = 0;
        for (const auto& entry : copied_map) {
            if (!entry.shadow_length || entry.continuation > 1 ||
                (!entry.continuation && !entry.guest_length) ||
                (entry.continuation && (entry.guest_length || entry.linear ||
                    entry.guest_offset > guest_size)) ||
                entry.shadow_offset != shadow_covered ||
                entry.guest_offset != guest_covered ||
                entry.shadow_length > translated_size - shadow_covered ||
                entry.guest_length > guest_size - guest_covered ||
                (entry.linear && entry.shadow_length != entry.guest_length))
                return -1;
            shadow_covered += entry.shadow_length;
            if (!entry.continuation) guest_covered += entry.guest_length;
        }
        if (shadow_covered != translated_size || guest_covered != guest_size)
            return -1;

        std::lock_guard lock(images_mutex);
        const auto next = guest_shadow_ranges().lower_bound(begin);
        if (next != guest_shadow_ranges().end() &&
            next->first - begin < translated_size)
            return -1;
        if (next != guest_shadow_ranges().begin()) {
            const auto previous = std::prev(next);
            if (begin - previous->first < previous->second.size)
                return -1;
        }
        const auto thunk_next = guest_thunk_ranges.lower_bound(begin);
        if (thunk_next != guest_thunk_ranges.end() &&
            thunk_next->first < begin + translated_size)
            return -1;
        if (thunk_next != guest_thunk_ranges.begin()) {
            const auto previous = std::prev(thunk_next);
            if (previous->first + previous->second.size > begin) return -1;
        }
        // Owner-bound thunks are staged before the shadow range is published.
        // Validate only this owner's indexed thunks, not every thunk in the
        // process. This pass is proportional to this image's own thunks.
        if (const auto owned = guest_thunks_by_owner.find(begin);
            owned != guest_thunks_by_owner.end()) {
            for (const auto address : owned->second) {
                const auto thunk = guest_thunk_ranges.find(address);
                if (thunk == guest_thunk_ranges.end() ||
                    thunk->second.owner_shadow_begin != begin ||
                    thunk->second.guest_pc < guest_begin ||
                    thunk->second.guest_pc - guest_begin >= guest_size)
                    return -1;
            }
        }
        const auto [shadow, inserted] = guest_shadow_ranges().emplace(begin,
            GuestShadowRange{begin, translated_size, guest_begin, guest_size,
                source_object_id, source_backing_offset, source_generation,
                std::move(copied_map), false});
        (void)shadow;
        if (!inserted) return -1;
        return 0;
    } catch (const std::bad_alloc&) {
        return -1;
    }
}

extern "C" BIONIC_API bool winand_activate_guest_shadow_range(
        const void* translated_begin, size_t size) {
    const auto begin = reinterpret_cast<uintptr_t>(translated_begin);
    if (!begin || !size) return false;
    std::lock_guard lock(images_mutex);
    const auto found = guest_shadow_ranges().find(begin);
    if (found == guest_shadow_ranges().end() || found->second.size != size)
        return false;
    found->second.active = true;
    if (const auto owned = guest_thunks_by_owner.find(begin);
        owned != guest_thunks_by_owner.end()) {
        for (const auto address : owned->second) {
            const auto thunk = guest_thunk_ranges.find(address);
            if (thunk != guest_thunk_ranges.end()) thunk->second.published = true;
        }
    }
    return true;
}

extern "C" BIONIC_API void winand_unregister_guest_shadow_range(
        const void* translated_begin, size_t size) {
    const auto begin = reinterpret_cast<uintptr_t>(translated_begin);
    std::lock_guard lock(images_mutex);
    const auto found = guest_shadow_ranges().find(begin);
    bool remove_owned_thunks = found == guest_shadow_ranges().end();
    if (found != guest_shadow_ranges().end() && found->second.size == size) {
        guest_shadow_ranges().erase(found);
        remove_owned_thunks = true;
    }
    if (remove_owned_thunks) {
        if (const auto owned = guest_thunks_by_owner.find(begin);
            owned != guest_thunks_by_owner.end()) {
            for (const auto address : owned->second)
                guest_thunk_ranges.erase(address);
            guest_thunks_by_owner.erase(owned);
        }
    }
}

extern "C" BIONIC_API bool winand_guest_shadow_location_for_pc(
        uintptr_t translated_pc, uintptr_t* guest_pc, uint64_t* source_object_id,
        uint64_t* source_backing_offset, uint64_t* source_generation,
        uintptr_t* translated_offset) {
    if (winand_guest_jit_active_shadow_location(translated_pc, guest_pc,
            source_object_id, source_backing_offset, source_generation,
            translated_offset))
        return true;
    std::lock_guard lock(images_mutex);
    const auto after = guest_shadow_ranges().upper_bound(translated_pc);
    if (after == guest_shadow_ranges().begin()) return false;
    const auto& range = std::prev(after)->second;
    if (!range.active || translated_pc < range.begin ||
        translated_pc - range.begin >= range.size)
        return false;
    const auto offset = translated_pc - range.begin;
    const auto map_after = std::upper_bound(range.pc_map.begin(), range.pc_map.end(), offset,
        [](uintptr_t translated_offset, const winand_guest_pc_map_entry& entry) {
            return translated_offset < entry.shadow_offset;
        });
    if (map_after == range.pc_map.begin()) return false;
    const auto& mapping = *std::prev(map_after);
    if (offset < mapping.shadow_offset ||
        offset - mapping.shadow_offset >= mapping.shadow_length)
        return false;
    const uintptr_t guest_offset = mapping.guest_offset +
        (mapping.linear ? offset - mapping.shadow_offset : 0);
    if (guest_pc) *guest_pc = range.guest_begin + guest_offset;
    if (source_object_id) *source_object_id = range.source_object_id;
    if (source_backing_offset)
        *source_backing_offset = range.source_object_id
            ? range.source_backing_offset + guest_offset : 0;
    if (source_generation) *source_generation = range.source_generation;
    if (translated_offset) *translated_offset = offset;
    return true;
}

// Shadow-PC reconstruction: if `pc` lies in a registered thunk, returns true
// and writes the guest-visible PC plus the offset inside the thunk. Used by
// fault reporting and unwind consumers. `guest_pc`/`thunk_offset` may be null.
extern "C" BIONIC_API bool winand_guest_pc_for_shadow(uintptr_t pc, uintptr_t* guest_pc,
                                                      uintptr_t* thunk_offset) {
    std::lock_guard lock(images_mutex);
    auto thunk = guest_thunk_ranges.upper_bound(pc);
    if (thunk != guest_thunk_ranges.begin()) {
        const auto& candidate = std::prev(thunk)->second;
        if (candidate.published && pc >= candidate.begin &&
            pc - candidate.begin < candidate.size) {
            if (guest_pc) *guest_pc = candidate.guest_pc;
            if (thunk_offset) *thunk_offset = pc - candidate.begin;
            return true;
        }
    }
    return winand_guest_shadow_location_for_pc(pc, guest_pc, nullptr, nullptr,
                                                nullptr, thunk_offset);
}

bool winand_is_guest_code(uintptr_t pc) noexcept {
    return winand_is_guest_code_range(pc, 1);
}

int winand_register_phdrs(const void* base, const char* path, const void* headers,
                          uint16_t count, uint64_t tls_module, void* cfi_check) {
    try {
        auto image = std::make_shared<Image>(reinterpret_cast<uintptr_t>(base), std::string(path),
            std::vector<Elf64_Phdr>(count), tls_module, cfi_check);
        std::memcpy(image->headers.data(), headers, count * sizeof(Elf64_Phdr));
        std::lock_guard lock(images_mutex);
        std::erase_if(image_owners, [](const auto& entry) {
            return entry.second.expired();
        });
        if (!image_owners.emplace(image.get(), image).second) return -1;
        try {
            if (!images_by_base.emplace(image->base, image).second) {
                image_owners.erase(image.get());
                return -1;
            }
            images.push_back(image);
        } catch (...) {
            images_by_base.erase(image->base);
            image_owners.erase(image.get());
            throw;
        }
        image->owns_mapping = true;
        ++loads;
        return 0;
    } catch (const std::bad_alloc&) {
        return -1;
    }
}

extern "C" BIONIC_API void __cfi_slowpath_diag(uint64_t type, void* target, void* diagnostic) {
    std::shared_ptr<const Image> owner;
    const auto address = reinterpret_cast<uintptr_t>(target);
    {
        std::lock_guard lock(images_mutex);
        for (const auto& image : images) {
            if (address < image->base) continue;
            const auto offset = address - image->base;
            for (const auto& header : image->headers) {
                // CFI slow paths may receive vtables from non-executable load segments.
                if (header.p_type != 1 || offset < header.p_vaddr ||
                    offset - header.p_vaddr >= header.p_memsz) continue;
                owner = image;
                break;
            }
            if (owner) break;
        }
    }
    if (!owner) bionic_abort();
    // AOSP's CFI shadow marks libraries without __cfi_check as unchecked.
    // They are valid CFI targets, but cannot perform an instrumented check.
    if (!owner->cfi_check) return;
    using Check = void (BIONIC_CALL *)(uint64_t, void*, void*);
    if (!winand_invoke_guest_entry(reinterpret_cast<Check>(owner->cfi_check),
            type, target, diagnostic)) {
        std::fprintf(stderr, "[WinAnd WUGE] Cannot admit ELF CFI check in %s\n",
            owner->path.c_str());
        bionic_abort();
    }
}

extern "C" BIONIC_API void __cfi_slowpath(uint64_t type, void* target) {
    __cfi_slowpath_diag(type, target, nullptr);
}

void winand_unregister_phdrs(const void* base) {
    std::shared_ptr<const Image> previous;
    {
        std::lock_guard lock(images_mutex);
        const auto indexed = images_by_base.find(reinterpret_cast<uintptr_t>(base));
        if (indexed == images_by_base.end()) return;
        previous = indexed->second.lock();
        images_by_base.erase(indexed);
        if (!previous) return;
        const auto entry = std::ranges::find(images, previous);
        if (entry != images.end()) images.erase(entry);
        ++unloads;
    }
}

int dl_iterate_phdr(winand_phdr_callback callback, void* data) {
    if (!callback) return 0;
    std::vector<std::shared_ptr<const Image>> snapshot;
    unsigned long long added;
    unsigned long long removed;
    try {
        std::lock_guard lock(images_mutex);
        snapshot = images;
        added = loads;
        removed = unloads;
    } catch (const std::bad_alloc&) {
        return -1;
    }
    for (const auto& image : snapshot) {
        dl_phdr_info info{image->base, image->path.c_str(), image->headers.data(),
            static_cast<uint16_t>(image->headers.size()), added, removed,
            image->tls_module, winand_tls_peek(image->tls_module)};
        if (const int result = winand_invoke_guest_phdr_callback(
                callback, &info, sizeof(info), data)) return result;
    }
    return 0;
}
