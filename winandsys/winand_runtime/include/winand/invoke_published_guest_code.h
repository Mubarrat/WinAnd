#pragma once

#include "libc/guest_code_identity.h"

#include <cstddef>
#include <functional>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <type_traits>
#include <utility>

namespace winand::guest {

namespace detail {
template <typename Function>
void ValidatePublishedGuestEntry(const void* code, std::size_t length,
                                 Function function) {
    if (!code || !length || !function)
        throw std::invalid_argument("Published guest-code range or function is invalid");
    const auto begin = reinterpret_cast<std::uintptr_t>(code);
    if (length > (std::numeric_limits<std::uintptr_t>::max)() - begin)
        throw std::invalid_argument("Published guest-code range overflows the address space");
    const auto entry = reinterpret_cast<std::uintptr_t>(function);
    if (entry < begin || entry >= begin + length)
        throw std::invalid_argument("Guest function pointer is outside the published code range");
}
}  // namespace detail

class PublishedGuestCodeLease final {
public:
    PublishedGuestCodeLease(const void* code, std::size_t length) {
        if (!code || !length ||
            winand_guest_jit_query(code, length, &identity_) != 0 ||
            winand_guest_jit_acquire(code, length, &identity_, &lease_) != 0) {
            throw std::runtime_error("Cannot acquire the current published guest-code generation");
        }
    }

    PublishedGuestCodeLease(const void* code, std::size_t length,
                            const winand_guest_code_identity& expected_identity)
        : identity_(expected_identity) {
        if (!code || !length ||
            winand_guest_jit_acquire(code, length, &identity_, &lease_) != 0) {
            throw std::runtime_error("Published guest-code identity is stale or unavailable");
        }
    }

    PublishedGuestCodeLease(const PublishedGuestCodeLease&) = delete;
    PublishedGuestCodeLease& operator=(const PublishedGuestCodeLease&) = delete;

    PublishedGuestCodeLease(PublishedGuestCodeLease&& other) noexcept
        : identity_(other.identity_),
          lease_(std::exchange(other.lease_, winand_guest_code_lease{})) {}

    PublishedGuestCodeLease& operator=(PublishedGuestCodeLease&& other) noexcept {
        if (this != &other) {
            winand_guest_jit_release(&lease_);
            identity_ = other.identity_;
            lease_ = std::exchange(other.lease_, winand_guest_code_lease{});
        }
        return *this;
    }

    ~PublishedGuestCodeLease() { winand_guest_jit_release(&lease_); }

    const winand_guest_code_identity& identity() const noexcept { return identity_; }

private:
    winand_guest_code_identity identity_{};
    winand_guest_code_lease lease_{};
};

// Invoke a typed entry within the exact published range while its generation
// is leased. Return values must be values or void. Reference returns are
// rejected because they could outlive the code lease.
template <typename Function, typename... Args>
decltype(auto) InvokePublishedGuestCode(const void* code, std::size_t length,
                                        Function function, Args&&... args) {
    static_assert(std::is_pointer_v<Function> &&
                  std::is_function_v<std::remove_pointer_t<Function>>,
                  "function must be a typed guest function pointer");
    static_assert(!std::is_reference_v<std::invoke_result_t<Function, Args...>>,
                  "guest functions invoked under a lease cannot return references");
    detail::ValidatePublishedGuestEntry(code, length, function);
    PublishedGuestCodeLease lease(code, length);
    return std::invoke(function, std::forward<Args>(args)...);
}

template <typename Function, typename... Args>
decltype(auto) InvokePublishedGuestCode(const void* code, std::size_t length,
                                        const winand_guest_code_identity& expected_identity,
                                        Function function, Args&&... args) {
    static_assert(std::is_pointer_v<Function> &&
                  std::is_function_v<std::remove_pointer_t<Function>>,
                  "function must be a typed guest function pointer");
    static_assert(!std::is_reference_v<std::invoke_result_t<Function, Args...>>,
                  "guest functions invoked under a lease cannot return references");
    detail::ValidatePublishedGuestEntry(code, length, function);
    PublishedGuestCodeLease lease(code, length, expected_identity);
    return std::invoke(function, std::forward<Args>(args)...);
}

}  // namespace winand::guest
