#include "libc/stdlib.h"
#include "libc/guest_callback.h"
#include "libc/errno.h"

namespace {

struct CompareContext {
    bionic_compare_fn callback = nullptr;
    bool failed = false;
};

int compare_items(void* context, const void* left, const void* right) {
    auto& state = *static_cast<CompareContext*>(context);
    if (state.failed) return 0;
    int result = 0;
    if (!winand_invoke_guest_callback(state.callback, result, left, right)) {
        state.failed = true;
        return 0;
    }
    return result;
}

} // namespace

void bionic_qsort(void* base, size_t count, size_t size, bionic_compare_fn compare) {
    if (count < 2 || !base || !size || !compare) return;
    CompareContext context{compare};
    qsort_s(base, count, size, compare_items, &context);
    if (context.failed) errno = 14;
}

extern "C" BIONIC_CALL void* bionic_bsearch(const void* key, const void* base, size_t count,
                                            size_t size, bionic_compare_fn compare) {
    if (!key || !base || !size || !compare) return nullptr;
    auto* first = static_cast<const unsigned char*>(base);
    while (count) {
        const size_t middle = count / 2;
        const auto* item = first + middle * size;
        int order = 0;
        if (!winand_invoke_guest_callback(compare, order, key, item)) {
            errno = 14;
            return nullptr;
        }
        if (order == 0) return const_cast<unsigned char*>(item);
        if (order < 0) count = middle;
        else {
            first = item + size;
            count -= middle + 1;
        }
    }
    return nullptr;
}

