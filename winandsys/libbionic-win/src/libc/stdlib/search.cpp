#include "libc/search.h"
#include "libc/guest_callback.h"

#include <new>

#include "libc/errno.h"

namespace {

struct Node {
    const void* key;
    void* left = nullptr;
    void* right = nullptr;
};

bool find_slot(const void* key, void** slot, bionic_search_compare compare,
               Node*& parent, void*** result) {
    while (auto* node = static_cast<Node*>(*slot)) {
        int order = 0;
        if (!winand_invoke_guest_callback(compare, order, key, node->key))
            return false;
        if (order == 0) break;
        parent = node;
        slot = order < 0 ? &node->left : &node->right;
    }
    *result = slot;
    return true;
}

} // namespace

void* tsearch(const void* key, void** root, bionic_search_compare compare) {
    if (!root || !compare) return nullptr;
    Node* parent = nullptr;
    void** slot = nullptr;
    if (!find_slot(key, root, compare, parent, &slot)) {
        errno = 14;
        return nullptr;
    }
    if (!*slot) {
        *slot = new (std::nothrow) Node{key};
        if (!*slot) errno = 12;
    }
    return *slot;
}

void* tfind(const void* key, void* const* root, bionic_search_compare compare) {
    if (!root || !compare) return nullptr;
    auto* node = static_cast<Node*>(*root);
    while (node) {
        int order = 0;
        if (!winand_invoke_guest_callback(compare, order, key, node->key)) {
            errno = 14;
            return nullptr;
        }
        if (order == 0) return node;
        node = static_cast<Node*>(order < 0 ? node->left : node->right);
    }
    return nullptr;
}

void* tdelete(const void* key, void** root, bionic_search_compare compare) {
    if (!root || !compare) return nullptr;
    Node* parent = nullptr;
    void** slot = nullptr;
    if (!find_slot(key, root, compare, parent, &slot)) {
        errno = 14;
        return nullptr;
    }
    auto* node = static_cast<Node*>(*slot);
    if (!node) return nullptr;
    if (node->left && node->right) {
        auto** successor_slot = &node->right;
        auto* successor = static_cast<Node*>(*successor_slot);
        while (successor->left) {
            successor_slot = &successor->left;
            successor = static_cast<Node*>(*successor_slot);
        }
        *successor_slot = successor->right;
        successor->left = node->left;
        successor->right = node->right;
        *slot = successor;
    } else {
        *slot = node->left ? node->left : node->right;
    }
    delete node;
    // POSIX leaves the return value unspecified when deleting the root.
    return parent ? parent : *root;
}

void tdestroy(void* root, bionic_search_free free_key) {
    auto* node = static_cast<Node*>(root);
    while (node) {
        if (auto* left = static_cast<Node*>(node->left)) {
            node->left = left->right;
            left->right = node;
            node = left;
        } else {
            auto* next = static_cast<Node*>(node->right);
            if (free_key && !winand_invoke_guest_callback(
                    free_key, const_cast<void*>(node->key)))
                errno = 14;
            delete node;
            node = next;
        }
    }
}
