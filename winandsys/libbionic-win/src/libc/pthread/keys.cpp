#include "libc/pthread.h"
#include "libdl/image_lifetime.h"

#include <array>
#include <mutex>
#include <utility>

namespace {

using Destructor = void (BIONIC_CALL *)(void*);

struct Key {
    uint64_t generation = 0;
    Destructor destructor = nullptr;
    bool active = false;
};

struct KeyValue {
    uint64_t generation = 0;
    const void* value = nullptr;
    std::shared_ptr<const void> image;
};

std::mutex key_mutex;
std::array<Key, PTHREAD_KEYS_MAX> keys;

struct ThreadValues {
    std::array<KeyValue, PTHREAD_KEYS_MAX> entries{};
    bool cleaning = false;

    void cleanup() {
        if (cleaning) return;
        cleaning = true;
        for (unsigned round = 0; round < PTHREAD_DESTRUCTOR_ITERATIONS; ++round) {
            bool invoked = false;
            for (size_t i = 0; i < entries.size(); ++i) {
                auto& entry = entries[i];
                if (!entry.value) continue;
                Destructor destructor = nullptr;
                {
                    std::lock_guard lock(key_mutex);
                    const auto& key = keys[i];
                    if (key.active && key.generation == entry.generation) {
                        destructor = key.destructor;
                    }
                }
                auto pending = std::exchange(entry, {});
                if (destructor) {
                    destructor(const_cast<void*>(pending.value));
                    invoked = true;
                }
            }
            if (!invoked) break;
        }
        entries = {};
        cleaning = false;
    }

    ~ThreadValues() {
        cleanup();
    }
};

thread_local ThreadValues values;

bool valid_key(pthread_key_t key) {
    return key >= 0 && static_cast<size_t>(key) < keys.size();
}

} // namespace

namespace bionic {

void cleanup_pthread_keys() {
    values.cleanup();
}

} // namespace bionic

int pthread_key_create(pthread_key_t* key, void (BIONIC_CALL *destructor)(void*)) {
    std::lock_guard lock(key_mutex);
    for (size_t i = 0; i < keys.size(); ++i) {
        auto& candidate = keys[i];
        if (candidate.active) continue;
        ++candidate.generation;
        candidate.destructor = destructor;
        candidate.active = true;
        *key = static_cast<pthread_key_t>(i);
        return 0;
    }
    return 11;
}

int pthread_key_delete(pthread_key_t key) {
    if (!valid_key(key)) return 22;
    std::lock_guard lock(key_mutex);
    auto& slot = keys[key];
    if (!slot.active) return 22;
    slot.active = false;
    slot.destructor = nullptr;
    return 0;
}

int pthread_setspecific(pthread_key_t key, const void* value) {
    if (!valid_key(key)) return 22;
    KeyValue previous;
    {
        std::lock_guard lock(key_mutex);
        const auto& slot = keys[key];
        if (!slot.active) return 22;
        auto image = value && slot.destructor
            ? bionic::pin_elf_image(reinterpret_cast<uintptr_t>(slot.destructor)) : nullptr;
        previous = std::exchange(values.entries[key], KeyValue{slot.generation, value, std::move(image)});
    }
    return 0;
}

void* pthread_getspecific(pthread_key_t key) {
    if (!valid_key(key)) return nullptr;
    std::lock_guard lock(key_mutex);
    const auto& slot = keys[key];
    const auto& entry = values.entries[key];
    return slot.active && slot.generation == entry.generation ? const_cast<void*>(entry.value) :
                                                               nullptr;
}
