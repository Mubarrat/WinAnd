#include "libc/link.h"
#include "libc/tls.h"
#include "winand/mapped_image.h"

#include <algorithm>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace {

struct Image {
    uintptr_t base;
    std::string path;
    std::vector<Elf64_Phdr> headers;
    uint64_t tls_module;
};

std::mutex images_mutex;
std::vector<std::shared_ptr<const Image>> images;
unsigned long long loads = 0;
unsigned long long unloads = 0;

} // namespace

bool winand_is_guest_code(uintptr_t pc) noexcept {
    std::unique_lock lock(images_mutex, std::try_to_lock);
    if (!lock) return false;
    for (const auto& image : images) {
        if (pc < image->base) continue;
        const auto offset = pc - image->base;
        for (const auto& header : image->headers) {
            if (header.p_type == 1 && (header.p_flags & 1) &&
                offset >= header.p_vaddr && offset - header.p_vaddr < header.p_memsz)
                return true;
        }
    }
    return false;
}

int winand_register_phdrs(const void* base, const char* path, const void* headers,
                          uint16_t count, uint64_t tls_module) {
    try {
        auto image = std::make_shared<Image>(Image{reinterpret_cast<uintptr_t>(base), path,
            std::vector<Elf64_Phdr>(count), tls_module});
        std::memcpy(image->headers.data(), headers, count * sizeof(Elf64_Phdr));
        std::lock_guard lock(images_mutex);
        images.push_back(std::move(image));
        ++loads;
        return 0;
    } catch (const std::bad_alloc&) {
        return -1;
    }
}

void winand_unregister_phdrs(const void* base) {
    std::lock_guard lock(images_mutex);
    unloads += std::erase_if(images, [&](const auto& image) {
        return image->base == reinterpret_cast<uintptr_t>(base);
    });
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
