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

