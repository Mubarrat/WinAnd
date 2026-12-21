#include "export.h"
#include "libc/guest_callback.h"

#include <algorithm>
#include <iterator>
#include <list>
#include <mutex>
#include <new>

namespace {

using Destructor = void (BIONIC_CALL *)(void*);

struct Registration {
    Destructor callback;
    void* argument;
    void* dso;
};

struct Registry {
    std::mutex mutex;
    std::list<Registration> pending;
};

Registry& registry() {
    static Registry instance;
    return instance;
}

} // namespace

extern "C" {

BIONIC_API int __cxa_atexit(Destructor callback, void* argument, void* dso) {
    try {
        auto& state = registry();
        std::lock_guard lock(state.mutex);
        state.pending.push_back({callback, argument, dso});
        return 0;
    } catch (const std::bad_alloc&) {
        return -1;
    }
}

BIONIC_API void __cxa_finalize(void* dso) {
    auto& state = registry();
    for (;;) {
        Registration next{};
        {
            std::lock_guard lock(state.mutex);
            const auto match = std::find_if(state.pending.rbegin(), state.pending.rend(),
                [dso](const Registration& item) { return !dso || item.dso == dso; });
            if (match == state.pending.rend()) return;
            next = *match;
            state.pending.erase(std::prev(match.base()));
        }
        // Claim the entry before invoking guest code, which may re-enter finalization.
        (void)winand_invoke_guest_destructor(next.callback, next.argument);
    }
}

}
