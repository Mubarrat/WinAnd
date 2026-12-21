#include "libc/pthread.h"
#include "libc/guest_callback.h"
#include "libc/link.h"
#include "libc/sys/mman.h"
#include "libc/errno.h"
#include "libdl/image_lifetime.h"

#include <Windows.h>
#include <array>
#include <cstdio>
#include <memory>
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
    winand_guest_code_lease guest_lease{};

    KeyValue() = default;
    KeyValue(uint64_t key_generation, const void* key_value,
             std::shared_ptr<const void> image_owner,
             winand_guest_code_lease execution_lease) noexcept
        : generation(key_generation), value(key_value), image(std::move(image_owner)),
          guest_lease(execution_lease) {}
    KeyValue(const KeyValue&) = delete;
    KeyValue& operator=(const KeyValue&) = delete;
    KeyValue(KeyValue&& other) noexcept
        : generation(std::exchange(other.generation, 0)),
          value(std::exchange(other.value, nullptr)), image(std::move(other.image)),
          guest_lease(std::exchange(other.guest_lease, winand_guest_code_lease{})) {}
    KeyValue& operator=(KeyValue&& other) noexcept {
        if (this == &other) return *this;
        winand_guest_jit_release(&guest_lease);
        generation = std::exchange(other.generation, 0);
        value = std::exchange(other.value, nullptr);
        image = std::move(other.image);
        guest_lease = std::exchange(other.guest_lease, winand_guest_code_lease{});
        return *this;
    }
    ~KeyValue() { winand_guest_jit_release(&guest_lease); }
};

std::mutex key_mutex;
std::array<Key, PTHREAD_KEYS_MAX> keys;
struct ThreadValues;
ThreadValues* thread_values_head = nullptr;

struct ThreadValues {
    std::array<KeyValue, PTHREAD_KEYS_MAX> entries{};
    bool cleaning = false;
    ThreadValues* registry_next = nullptr;

    ThreadValues() {
        std::lock_guard lock(key_mutex);
        registry_next = thread_values_head;
        thread_values_head = this;
    }

    void cleanup() {
        if (cleaning) return;
        cleaning = true;
        for (unsigned round = 0; round < PTHREAD_DESTRUCTOR_ITERATIONS; ++round) {
            bool invoked = false;
            for (size_t i = 0; i < entries.size(); ++i) {
                KeyValue pending;
                Destructor destructor = nullptr;
                bool has_value = false;
                {
                    std::lock_guard lock(key_mutex);
                    auto& entry = entries[i];
                    if (!entry.value) continue;
                    has_value = true;
                    const auto& key = keys[i];
                    if (key.active && key.generation == entry.generation) {
                        destructor = key.destructor;
                    }
                    pending = std::exchange(entry, KeyValue{});
                }
                if (!has_value) continue;
                if (destructor) {
                    const int saved_errno = errno;
                    MEMORY_BASIC_INFORMATION region{};
                    const auto address = reinterpret_cast<const void*>(destructor);
                    const bool mapped = ::VirtualQuery(address, &region, sizeof(region)) ==
                        sizeof(region);
                    const DWORD protection = mapped ? region.Protect & 0xff : 0;
                    const bool executable = mapped && region.State == MEM_COMMIT &&
                        (protection == PAGE_EXECUTE || protection == PAGE_EXECUTE_READ ||
                         protection == PAGE_EXECUTE_READWRITE ||
                         protection == PAGE_EXECUTE_WRITECOPY);
                    const bool guest_code = pending.guest_lease.opaque || pending.image ||
                        winand_is_guest_code_range(reinterpret_cast<uintptr_t>(address), 1) ||
                        winand_guest_jit_generation(address, 1) != 0;
                    bool invoked_destructor = false;
                    if (pending.guest_lease.opaque) {
                        auto* shadow = winand_guest_jit_lease_entry(
                            &pending.guest_lease, address);
                        if (shadow) {
                            reinterpret_cast<Destructor>(shadow)(
                                const_cast<void*>(pending.value));
                            invoked_destructor = true;
                        }
                    } else if (pending.image) {
                        invoked_destructor = winand_dispatch_guest_image_callback(
                            pending.image.get(), address,
                            const_cast<void*>(pending.value)) == 0;
                        if (!invoked_destructor)
                            invoked_destructor = winand_invoke_guest_destructor(
                                destructor, const_cast<void*>(pending.value));
                    } else if (executable) {
                        if (!guest_code) {
                            destructor(const_cast<void*>(pending.value));
                            invoked_destructor = true;
                        }
                    }
                    if (!invoked_destructor) {
                        char description[256]{};
                        winand_describe_guest_address(
                            reinterpret_cast<uintptr_t>(address), description,
                            sizeof(description));
                        std::fprintf(stderr,
                            "[WinAnd WUGE callback] pthread-key destructor "
                            "target=%p action=skipped pinned_image=%u guest_code=%u query=%u state=0x%lx "
                            "protect=0x%lx allocation_base=%p mapping=%s\n",
                            address, pending.image ? 1u : 0u,
                            guest_code ? 1u : 0u, mapped ? 1u : 0u,
                            static_cast<unsigned long>(region.State),
                            static_cast<unsigned long>(region.Protect), region.AllocationBase,
                            description[0] ? description : "<unregistered>");
                    }
                    errno = saved_errno;
                    if (invoked_destructor) {
                        invoked = true;
                    }
                }
            }
            if (!invoked) break;
        }
        entries = {};
        cleaning = false;
    }

    ~ThreadValues() {
        cleanup();
        std::lock_guard lock(key_mutex);
        ThreadValues** current = &thread_values_head;
        while (*current && *current != this)
            current = &(*current)->registry_next;
        if (*current == this) *current = registry_next;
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
    for (auto* thread = thread_values_head; thread; thread = thread->registry_next)
        thread->entries[key] = KeyValue{};
    return 0;
}

int pthread_setspecific(pthread_key_t key, const void* value) {
    if (!valid_key(key)) return 22;
    uint64_t generation = 0;
    Destructor destructor = nullptr;
    {
        std::lock_guard lock(key_mutex);
        const auto& slot = keys[key];
        if (!slot.active) return 22;
        generation = slot.generation;
        destructor = slot.destructor;
    }

    std::shared_ptr<const void> image;
    winand_guest_code_lease execution_lease{};
    if (value && destructor) {
        const auto address = reinterpret_cast<const void*>(destructor);
        image = bionic::pin_elf_image(reinterpret_cast<uintptr_t>(destructor));
        const int saved_errno = errno;
        winand_guest_code_identity identity{};
        const int acquire_result = winand_guest_jit_acquire_guest_entry(
            address, &identity, &execution_lease);
        errno = saved_errno;
        if (acquire_result != 0 && winand_guest_jit_generation(address, 1) != 0)
            return 22;
    }

    {
        std::lock_guard lock(key_mutex);
        const auto& slot = keys[key];
        if (!slot.active || slot.generation != generation ||
            slot.destructor != destructor) {
            winand_guest_jit_release(&execution_lease);
            return 22;
        }
        values.entries[key] = KeyValue{generation, value, std::move(image),
            std::exchange(execution_lease, winand_guest_code_lease{})};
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
