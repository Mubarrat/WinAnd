#include "libc/stdlib.h"

namespace {

int compare_items(void* context, const void* left, const void* right) {
    return (*static_cast<bionic_compare_fn*>(context))(left, right);
}

} // namespace

void bionic_qsort(void* base, size_t count, size_t size, bionic_compare_fn compare) {
    if (count < 2) return;
    qsort_s(base, count, size, compare_items, &compare);
}

extern "C" BIONIC_CALL void* bionic_bsearch(const void* key, const void* base, size_t count,
                                            size_t size, bionic_compare_fn compare) {
    auto* first = static_cast<const unsigned char*>(base);
    while (count) {
        const size_t middle = count / 2;
        const auto* item = first + middle * size;
        const int order = compare(key, item);
        if (order == 0) return const_cast<unsigned char*>(item);
        if (order < 0) count = middle;
        else {
            first = item + size;
            count -= middle + 1;
        }
    }
    return nullptr;
}

