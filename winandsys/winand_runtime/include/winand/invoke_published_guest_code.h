#pragma once

#include "libc/guest_code_identity.h"
#include "libc/guest_callback.h"

#include <cstddef>
#include <cstdint>
#include <format>
#include <functional>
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
        guest_begin_ = code;
        length_ = length;
        if (!code || !length ||
            winand_guest_jit_query(code, length, &identity_) != 0 ||
            winand_guest_jit_acquire(code, length, &identity_, &lease_) != 0) {
            throw std::runtime_error("Cannot acquire the current published guest-code generation");
        }
    }

    PublishedGuestCodeLease(const void* code, std::size_t length,
                            const winand_guest_code_identity& expected_identity)
        : identity_(expected_identity), guest_begin_(code), length_(length) {
        if (!code || !length ||
            winand_guest_jit_acquire(code, length, &identity_, &lease_) != 0) {
            throw std::runtime_error("Published guest-code identity is stale or unavailable");
        }
    }

    PublishedGuestCodeLease(const PublishedGuestCodeLease&) = delete;
    PublishedGuestCodeLease& operator=(const PublishedGuestCodeLease&) = delete;

    PublishedGuestCodeLease(PublishedGuestCodeLease&& other) noexcept
        : identity_(other.identity_),
          guest_begin_(std::exchange(other.guest_begin_, nullptr)),
          length_(std::exchange(other.length_, 0)),
          lease_(std::exchange(other.lease_, winand_guest_code_lease{})) {}

    PublishedGuestCodeLease& operator=(PublishedGuestCodeLease&& other) noexcept {
        if (this != &other) {
            winand_guest_jit_release(&lease_);
            identity_ = other.identity_;
            guest_begin_ = std::exchange(other.guest_begin_, nullptr);
            length_ = std::exchange(other.length_, 0);
            lease_ = std::exchange(other.lease_, winand_guest_code_lease{});
        }
        return *this;
    }

    ~PublishedGuestCodeLease() { winand_guest_jit_release(&lease_); }

    const winand_guest_code_identity& identity() const noexcept { return identity_; }
    template <typename Function>
    Function Resolve(Function function) const {
        const auto guest_begin = reinterpret_cast<std::uintptr_t>(guest_begin_);
        const auto guest_entry = reinterpret_cast<std::uintptr_t>(function);
        if (guest_entry < guest_begin || guest_entry - guest_begin >= length_)
            throw std::invalid_argument("Guest entry is outside the leased source range");
        void* shadow = winand_guest_jit_lease_entry(
            &lease_, reinterpret_cast<const void*>(guest_entry));
        if (!shadow) throw std::runtime_error("Published shadow entry is unavailable");
        return reinterpret_cast<Function>(shadow);
    }

private:
    winand_guest_code_identity identity_{};
    const void* guest_begin_ = nullptr;
    std::size_t length_ = 0;
    winand_guest_code_lease lease_{};
};

// Resolve a registered guest entry to its current shadow generation and keep
// that generation leased for the full typed call. This is for entries whose
// complete source range is registered with the WUGE image or publication
// registry; it does not make an unregistered function pointer safe.
template <typename Function, typename... Args>
auto InvokeGuestCodeEntry(Function function, Args&&... args)
    -> std::invoke_result_t<Function, Args...> {
    static_assert(std::is_pointer_v<Function> &&
                  std::is_function_v<std::remove_pointer_t<Function>>,
                  "function must be a typed guest function pointer");
    static_assert(!std::is_reference_v<std::invoke_result_t<Function, Args...>>,
                  "guest functions invoked under a lease cannot return references");
    if (!function)
        throw std::invalid_argument("Guest function entry is null");

    const auto guest_address = reinterpret_cast<std::uintptr_t>(function);
    using Result = std::invoke_result_t<Function, Args...>;
    if constexpr (std::is_void_v<Result>) {
        if (!winand_invoke_guest_entry(function, std::forward<Args>(args)...))
            throw std::runtime_error(std::format(
                "Guest function at {:#x} has no dispatchable generation or raised a structured exception",
                guest_address));
    } else {
        static_assert(std::is_trivially_destructible_v<Result> &&
                      std::is_trivially_copyable_v<Result> &&
                      std::is_default_constructible_v<Result> &&
                      std::is_copy_assignable_v<Result>,
            "Guest entry adapters require a default-constructible, trivially destructible result");
        Result result{};
        if (!winand_invoke_guest_entry(function, result,
                std::forward<Args>(args)...))
            throw std::runtime_error(std::format(
                "Guest function at {:#x} has no dispatchable generation or raised a structured exception",
                guest_address));
        return result;
    }
}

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
    return std::invoke(lease.Resolve(function), std::forward<Args>(args)...);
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
    return std::invoke(lease.Resolve(function), std::forward<Args>(args)...);
}

}  // namespace winand::guest
