#include "libc/tls.h"

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstring>
#include <map>
#include <mutex>
#include <new>
#include <vector>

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
thread_local std::map<uint64_t, Block> thread_blocks;

} // namespace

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
    thread_blocks.erase(module);
}

void* __tls_get_addr(const bionic_tls_index* index) {
    if (!index) return nullptr;
    try {
        std::lock_guard lock(modules_mutex);
        const auto module = modules.find(index->module);
        if (module == modules.end() || index->offset >= module->second.size) return nullptr;
        auto block = thread_blocks.try_emplace(index->module, module->second).first;
        return static_cast<unsigned char*>(block->second.data) + index->offset;
    } catch (const std::bad_alloc&) {
        return nullptr;
    }
}

void* winand_tls_peek(uint64_t module) {
    const auto entry = thread_blocks.find(module);
    return entry == thread_blocks.end() ? nullptr : entry->second.data;
}
