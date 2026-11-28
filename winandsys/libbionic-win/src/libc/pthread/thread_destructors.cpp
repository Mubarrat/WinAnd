#include "export.h"
#include "libc/tls.h"
#include "libdl/image_lifetime.h"

#include <memory>
#include <new>
#include <vector>

namespace {

using Destructor = void (BIONIC_CALL *)(void*);

struct Registration {
    Destructor callback;
    void* argument;
    std::shared_ptr<const void> image;
};

struct DestructorList {
    std::vector<Registration> pending;

    void drain() {
        while (!pending.empty()) {
            auto next = std::move(pending.back());
            pending.pop_back();
            next.callback(next.argument);
        }
    }

    ~DestructorList() { drain(); }
};

thread_local DestructorList list;

} // namespace

namespace bionic {
void finalize_thread_destructors() { list.drain(); }
}

extern "C" BIONIC_API int __cxa_thread_atexit_impl(Destructor callback, void* argument, void* dso) {
    if (!callback) return -1;
    try {
        // Construct the TLS block bookkeeping before the destructor list.
        winand_tls_peek(0);
        auto image = bionic::pin_elf_image(reinterpret_cast<std::uintptr_t>(dso));
        if (!image) image = bionic::pin_elf_image(reinterpret_cast<std::uintptr_t>(callback));
        list.pending.push_back({callback, argument, std::move(image)});
        return 0;
    } catch (const std::bad_alloc&) {
        return -1;
    }
}
