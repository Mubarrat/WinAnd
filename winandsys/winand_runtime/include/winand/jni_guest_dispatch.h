#pragma once

#include "winand/invoke_published_guest_code.h"
#include "libc/guest_callback.h"

#include <cstddef>
#include <stdexcept>
#include <type_traits>
#include <utility>

namespace winand::guest {

// A typed view over one JNI/JavaVM function-table entry. ART owns these
// functions as guest code; host-side JNI calls must therefore enter through
// WUGE dispatch so the active generation remains leased for the whole call.
template <typename Function>
class GuestJniFunction final {
    static_assert(std::is_pointer_v<Function> &&
                  std::is_function_v<std::remove_pointer_t<Function>>,
                  "Function must be a typed function pointer");

public:
    GuestJniFunction(void* const* table, std::size_t index) noexcept
        : function_(table ? reinterpret_cast<Function>(table[index]) : nullptr) {}

    explicit operator bool() const noexcept { return function_ != nullptr; }

    template <typename... Args>
    decltype(auto) operator()(Args&&... args) const {
        if (!function_)
            throw std::runtime_error("ART JNI function-table entry is null");
        using Result = std::invoke_result_t<Function, Args...>;
        if constexpr (std::is_void_v<Result>) {
            if (!winand_invoke_guest_callback(function_, std::forward<Args>(args)...))
                throw std::runtime_error("ART JNI function-table entry could not be admitted");
            return;
        } else {
            static_assert(!std::is_reference_v<Result>,
                          "JNI function-table entries cannot return references");
            Result result{};
            if (!winand_invoke_guest_callback(
                    function_, result, std::forward<Args>(args)...))
                throw std::runtime_error("ART JNI function-table entry could not be admitted");
            return result;
        }
    }

private:
    Function function_ = nullptr;
};

template <typename Function>
GuestJniFunction<Function> MakeGuestJniFunction(
    void* const* table, std::size_t index) noexcept {
    return GuestJniFunction<Function>(table, index);
}

}  // namespace winand::guest
