#include "libc/link.h"
#include "libc/tls.h"
#include "libc/stdlib.h"
#include "winand/mapped_image.h"
#include "image_lifetime.h"

#include <Windows.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_set>
#include <vector>

namespace {

struct Image {
    uintptr_t base;
    std::string path;
    std::vector<Elf64_Phdr> headers;
    uint64_t tls_module;
    void* cfi_check;
    bool owns_mapping = false;

    ~Image() {
        if (!owns_mapping) return;
        const auto* address = reinterpret_cast<const void*>(base);
        winand_unregister_image(address);
        if (tls_module) winand_tls_unregister(tls_module);
        VirtualFree(reinterpret_cast<void*>(base), 0, MEM_RELEASE);
    }
};

std::recursive_mutex images_mutex;
std::vector<std::shared_ptr<const Image>> images;
struct GuestCodeRange {
    uintptr_t begin;
    size_t size;
};
std::vector<GuestCodeRange> guest_jit_ranges;

// Shadow-code (thunk) ranges emitted by the ELF loader to implement single
// guest instructions. A fault inside a thunk faults at a host PC that is not
// guest-visible code; mapping it back to the guest site makes diagnostics
// and unwinds report the instruction the guest actually executed.
struct GuestThunkRange {
    uintptr_t begin;
    size_t size;
    uintptr_t guest_pc;
};
std::vector<GuestThunkRange> guest_thunk_ranges;
// O(1) duplicate guard for registration: framework restore registers
// ~1e5 thunks; a linear duplicate scan per registration is O(n^2) and
// dominated bundle construction (~50s). Begin addresses are unique per
// live image allocation, so keying on begin is sufficient.
std::unordered_set<uintptr_t> guest_thunk_begins;
unsigned long long loads = 0;
unsigned long long unloads = 0;

} // namespace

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
    for (const auto& thunk : guest_thunk_ranges) {
        if (pc >= thunk.begin && pc - thunk.begin < thunk.size) {
            char guest_desc[192]{};
            // Describe the guest PC through the image/JIT paths below by
            // temporarily recursing without the thunk check would loop;
            // inline the image search for the guest PC instead.
            bool described = false;
            for (const auto& range : guest_jit_ranges) {
                if (thunk.guest_pc >= range.begin &&
                    thunk.guest_pc - range.begin < range.size) {
                    std::snprintf(guest_desc, sizeof(guest_desc), "jit-cache+0x%llx",
                        static_cast<unsigned long long>(thunk.guest_pc - range.begin));
                    described = true;
                    break;
                }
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
    for (const auto& range : guest_jit_ranges) {
        if (pc >= range.begin && pc - range.begin < range.size) {
            const int written = std::snprintf(buffer, size, "jit-cache+0x%llx",
                static_cast<unsigned long long>(pc - range.begin));
            return written > 0 && static_cast<size_t>(written) < size ? written : -1;
        }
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
    for (const auto& range : guest_jit_ranges) {
        if (pc >= range.begin && pc - range.begin < range.size &&
            length <= range.size - (pc - range.begin))
            return true;
    }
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
        const auto duplicate = std::ranges::find_if(guest_jit_ranges, [&](const auto& range) {
            return range.begin == address && range.size == size;
        });
        if (duplicate != guest_jit_ranges.end()) return -1;
        guest_jit_ranges.push_back({address, size});
        return 0;
    } catch (const std::bad_alloc&) {
        return -1;
    }
}

extern "C" BIONIC_API void winand_unregister_guest_jit_code_range(const void* begin, size_t size) {
    const auto address = reinterpret_cast<uintptr_t>(begin);
    std::lock_guard lock(images_mutex);
    const auto range = std::ranges::find_if(guest_jit_ranges, [&](const auto& entry) {
        return entry.begin == address && entry.size == size;
    });
    if (range != guest_jit_ranges.end()) guest_jit_ranges.erase(range);
}

extern "C" BIONIC_API int winand_register_guest_thunk_range(const void* begin, size_t size,
                                                             uintptr_t guest_pc) {
    const auto address = reinterpret_cast<uintptr_t>(begin);
    if (!address || !size || size > UINTPTR_MAX - address) return -1;
    try {
        std::lock_guard lock(images_mutex);
        if (!guest_thunk_begins.insert(address).second) return -1;
        guest_thunk_ranges.push_back({address, size, guest_pc});
        return 0;
    } catch (const std::bad_alloc&) {
        return -1;
    }
}

extern "C" BIONIC_API void winand_unregister_guest_thunk_range(const void* begin, size_t size) {
    const auto address = reinterpret_cast<uintptr_t>(begin);
    std::lock_guard lock(images_mutex);
    const auto range = std::ranges::find_if(guest_thunk_ranges, [&](const auto& entry) {
        return entry.begin == address && entry.size == size;
    });
    if (range != guest_thunk_ranges.end()) {
        guest_thunk_ranges.erase(range);
        guest_thunk_begins.erase(address);
    }
}

// Shadow-PC reconstruction: if `pc` lies in a registered thunk, returns true
// and writes the guest-visible PC plus the offset inside the thunk. Used by
// fault reporting and unwind consumers. `guest_pc`/`thunk_offset` may be null.
extern "C" BIONIC_API bool winand_guest_pc_for_shadow(uintptr_t pc, uintptr_t* guest_pc,
                                                      uintptr_t* thunk_offset) {
    std::lock_guard lock(images_mutex);
    for (const auto& thunk : guest_thunk_ranges) {
        if (pc >= thunk.begin && pc - thunk.begin < thunk.size) {
            if (guest_pc) *guest_pc = thunk.guest_pc;
            if (thunk_offset) *thunk_offset = pc - thunk.begin;
            return true;
        }
    }
    return false;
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
        images.push_back(image);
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
    reinterpret_cast<Check>(owner->cfi_check)(type, target, diagnostic);
}

extern "C" BIONIC_API void __cfi_slowpath(uint64_t type, void* target) {
    __cfi_slowpath_diag(type, target, nullptr);
}

void winand_unregister_phdrs(const void* base) {
    std::shared_ptr<const Image> previous;
    {
        std::lock_guard lock(images_mutex);
        const auto entry = std::ranges::find_if(images, [&](const auto& image) {
            return image->base == reinterpret_cast<uintptr_t>(base);
        });
        if (entry == images.end()) return;
        previous = std::move(*entry);
        images.erase(entry);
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
        if (const int result = callback(&info, sizeof(info), data)) return result;
    }
    return 0;
}
