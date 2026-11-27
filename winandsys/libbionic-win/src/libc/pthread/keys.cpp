#include "libc/pthread.h"

#include <array>
#include <mutex>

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
};

std::mutex key_mutex;
std::array<Key, PTHREAD_KEYS_MAX> keys;

struct ThreadValues {
    std::array<KeyValue, PTHREAD_KEYS_MAX> entries{};
    bool cleaned = false;

    void cleanup() {
        if (cleaned) return;
        cleaned = true;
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
                auto* value = const_cast<void*>(entry.value);
                entry = {};
                if (destructor) {
                    destructor(value);
                    invoked = true;
                }
            }
            if (!invoked) break;
        }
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
    std::lock_guard lock(key_mutex);
    const auto& slot = keys[key];
    if (!slot.active) return 22;
    values.entries[key] = {slot.generation, value};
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
