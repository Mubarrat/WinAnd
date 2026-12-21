#include "libc/search.h"
#include "libc/stdlib.h"
#include "libc/guest_callback.h"
#include "libc/errno.h"

#include <cstring>
#include <new>
#include <string>
#include <vector>

namespace {

struct HNode {
    char* key = nullptr;
    void* data = nullptr;
    HNode* next = nullptr;
};

struct HTable {
    HNode** buckets = nullptr;
    size_t size = 0;
    std::vector<HNode*> entries;
};

thread_local HTable* active_table = nullptr;

unsigned hash_string(const char* key) {
    unsigned hash = 5381;
    while (key && *key) hash = hash * 33 + static_cast<unsigned char>(*key++);
    return hash;
}

HNode* find_node(HTable* table, const char* key) {
    if (!table || !key) return nullptr;
    HNode* node = table->buckets[hash_string(key) % table->size];
    while (node) {
        if (std::strcmp(node->key, key) == 0) return node;
        node = node->next;
    }
    return nullptr;
}

struct BNode {
    const void* key = nullptr;
    void* left = nullptr;
    void* right = nullptr;
};

bool walk_preorder(BNode* node, void (*fn)(const void*, void*), void* arg, int depth) {
    if (!node || !fn) return true;
    if (!winand_invoke_guest_callback(fn, node->key, arg)) return false;
    (void)depth;
    return walk_preorder(static_cast<BNode*>(node->left), fn, arg, depth + 1) &&
        walk_preorder(static_cast<BNode*>(node->right), fn, arg, depth + 1);
}

} // namespace

extern "C" BIONIC_CALL void bionic_twalk(const void* root, void (*action)(const void*, void*)) {
    if (!walk_preorder(const_cast<BNode*>(static_cast<const BNode*>(root)),
            action, nullptr, 0)) errno = 14;
}

extern "C" BIONIC_CALL void* bionic_lsearch(const void* key, void* base, size_t* count, size_t size,
                                            bionic_search_compare compare) {
    if (!key || !base || !count || !size || !compare) return nullptr;
    auto* entries = static_cast<unsigned char*>(base);
    for (size_t i = 0; i < *count; ++i) {
        int order = 0;
        if (!winand_invoke_guest_callback(compare, order, key, entries + i * size)) {
            errno = 14;
            return nullptr;
        }
        if (order == 0) return entries + i * size;
    }
    // Append: caller guarantees capacity (lsearch contract).
    unsigned char* slot = entries + *count * size;
    std::memcpy(slot, key, size);
    *count += 1;
    return slot;
}
extern "C" BIONIC_CALL void* bionic_lfind(const void* key, const void* base, size_t* count, size_t size,
                                          bionic_search_compare compare) {
    if (!key || !base || !count || !size || !compare) return nullptr;
    const auto* entries = static_cast<const unsigned char*>(base);
    for (size_t i = 0; i < *count; ++i) {
        int order = 0;
        if (!winand_invoke_guest_callback(compare, order, key, entries + i * size)) {
            errno = 14;
            return nullptr;
        }
        if (order == 0) return const_cast<unsigned char*>(entries + i * size);
    }
    return nullptr;
}

extern "C" BIONIC_CALL int bionic_hcreate(unsigned nel) {
    if (active_table) return 0;
    size_t buckets = 16;
    while (buckets < nel * 2 && buckets < (1u << 20)) buckets *= 2;
    auto* table = new (std::nothrow) HTable{};
    if (!table) return 0;
    table->buckets = new (std::nothrow) HNode*[buckets]{};
    if (!table->buckets) { delete table; return 0; }
    table->size = buckets;
    active_table = table;
    return 1;
}
extern "C" BIONIC_CALL void bionic_hdestroy(void) {
    if (!active_table) return;
    for (HNode* node : active_table->entries) {
        delete[] node->key;
        delete node;
    }
    delete[] active_table->buckets;
    delete active_table;
    active_table = nullptr;
}
struct BionicEntry {
    char* key;
    void* data;
};
extern "C" BIONIC_CALL BionicEntry* bionic_hsearch(BionicEntry item, int action) {
    // action: 0=FIND, 1=ENTER
    if (!active_table || !item.key) return nullptr;
    HNode* found = find_node(active_table, item.key);
    if (found) {
        static thread_local BionicEntry result;
        result.data = found->data;
        result.key = found->key;
        return &result;
    }
    if (action != 1) return nullptr;
    auto* node = new (std::nothrow) HNode{};
    if (!node) return nullptr;
    const size_t length = std::strlen(item.key) + 1;
    node->key = new (std::nothrow) char[length];
    if (!node->key) { delete node; return nullptr; }
    std::memcpy(node->key, item.key, length);
    node->data = item.data;
    const size_t bucket = hash_string(node->key) % active_table->size;
    node->next = active_table->buckets[bucket];
    active_table->buckets[bucket] = node;
    active_table->entries.push_back(node);
    static thread_local BionicEntry result;
    result.data = node->data;
    result.key = node->key;
    return &result;
}

// _r variants share the thread-local table (documented divergence).
extern "C" BIONIC_CALL int bionic_hcreate_r(unsigned nel, void* table_state) {
    (void)table_state;
    return bionic_hcreate(nel) ? 0 : -1;
}
extern "C" BIONIC_CALL void bionic_hdestroy_r(void* table_state) {
    (void)table_state;
    bionic_hdestroy();
}
extern "C" BIONIC_CALL BionicEntry* bionic_hsearch_r(BionicEntry item, int action, BionicEntry** result, void* table_state) {
    (void)table_state;
    *result = bionic_hsearch(item, action);
    return *result;
}

extern "C" BIONIC_CALL void bionic_insque(void* element, void* prev) {
    struct Entry { Entry* next; Entry* prev; };
    auto* node = static_cast<Entry*>(element);
    auto* previous = static_cast<Entry*>(prev);
    if (!previous) return;
    node->next = previous->next;
    node->prev = previous;
    if (previous->next) previous->next->prev = node;
    previous->next = node;
}
extern "C" BIONIC_CALL void bionic_remque(void* element) {
    struct Entry { Entry* next; Entry* prev; };
    auto* node = static_cast<Entry*>(element);
    if (!node) return;
    if (node->prev) node->prev->next = node->next;
    if (node->next) node->next->prev = node->prev;
}

// qsort_r (GNU order: base, nmemb, size, compar, arg). The comparator is a
// guest SysV callback; typing it MSVC here corrupts the stack on call.
extern "C" BIONIC_CALL void bionic_qsort_r(void* base, size_t count, size_t size,
                                           int (BIONIC_CALL *compar)(const void*, const void*, void*), void* arg) {
    if (!base || !compar || !size || count < 2) return;
    // Insertion sort keeps the thunk simple and stable; counts are small in guests.
    auto* bytes = static_cast<unsigned char*>(base);
    for (size_t i = 1; i < count; ++i) {
        std::vector<unsigned char> item(bytes + i * size, bytes + (i + 1) * size);
        size_t j = i;
        while (j > 0) {
            int order = 0;
            if (!winand_invoke_guest_callback(
                    compar, order, bytes + (j - 1) * size, item.data(), arg)) {
                errno = 14;
                return;
            }
            if (order <= 0) break;
            std::memmove(bytes + j * size, bytes + (j - 1) * size, size);
            --j;
        }
        std::memcpy(bytes + j * size, item.data(), size);
    }
}
