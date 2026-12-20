#pragma once

#include "libc/guest_code_identity.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>

namespace winand::guest {

using GuestAddress = std::uint64_t;
using GuestMemoryObjectId = std::uint64_t;
using GuestMemoryIdentity = ::winand_guest_code_identity;

// The identity is assigned by the existing Bionic executable-mapping registry.
// Aliases of one shared backing object retain the same object_id and backing
// offsets; a changed executable source generation receives a new generation.
// This is not a second allocator or mapping registry.
[[nodiscard]] constexpr bool IsValidGuestMemoryIdentity(
        const GuestMemoryIdentity& identity) noexcept {
    return identity.object_id != 0 && identity.object_generation != 0;
}

[[nodiscard]] constexpr bool SameGuestBackingObject(
        const GuestMemoryIdentity& left,
        const GuestMemoryIdentity& right) noexcept {
    return left.object_id != 0 && left.object_id == right.object_id;
}

[[nodiscard]] constexpr bool SameGuestSourceRange(
        const GuestMemoryIdentity& left,
        const GuestMemoryIdentity& right) noexcept {
    return IsValidGuestMemoryIdentity(left) &&
        left.object_id == right.object_id &&
        left.backing_offset == right.backing_offset &&
        left.object_generation == right.object_generation;
}

// Non-owning access to guest memory. Addresses are guest virtual addresses,
// never host pointers. The provider owns the mapping/lifetime policy and must
// validate permissions, bounds, aliasing, and concurrent invalidation. A read
// used for dispatch must be synchronized with the provider's code-publication
// and invalidation rules; this view does not itself grant an execution lease.
// Callback functions must not throw. A write callback must be failure-atomic:
// false means no guest bytes were modified. A failed read's destination must
// be treated as unspecified. Identity queries must describe the entire range
// with one backing object and generation, or fail. This table deliberately
// has no virtual dispatch or ownership.
struct GuestMemoryAccess final {
    using ReadFunction = bool (*)(
        void* context, GuestAddress guest_address,
        std::span<std::byte> destination) noexcept;
    using WriteFunction = bool (*)(
        void* context, GuestAddress guest_address,
        std::span<const std::byte> source) noexcept;
    using QueryIdentityFunction = bool (*)(
        void* context, GuestAddress guest_address, std::size_t length,
        GuestMemoryIdentity& identity) noexcept;

    void* context = nullptr;
    ReadFunction read = nullptr;
    WriteFunction write = nullptr;
    QueryIdentityFunction query_identity = nullptr;

    [[nodiscard]] bool Read(
            GuestAddress address, std::span<std::byte> destination) const noexcept {
        if (!read || destination.empty() ||
            destination.size() > std::numeric_limits<std::uint64_t>::max() - address)
            return false;
        return read(context, address, destination);
    }

    [[nodiscard]] bool Write(
            GuestAddress address, std::span<const std::byte> source) const noexcept {
        if (!write || source.empty() ||
            source.size() > std::numeric_limits<std::uint64_t>::max() - address)
            return false;
        return write(context, address, source);
    }

    [[nodiscard]] bool QueryIdentity(
            GuestAddress address, std::size_t length,
            GuestMemoryIdentity& identity) const noexcept {
        identity = {};
        if (!query_identity || !length ||
            length > std::numeric_limits<std::uint64_t>::max() - address)
            return false;
        if (!query_identity(context, address, length, identity) ||
            !IsValidGuestMemoryIdentity(identity)) {
            identity = {};
            return false;
        }
        return true;
    }

    // Compatibility adapter for the existing indirect-branch target reader.
    // Decode the qword as x86-64 little-endian independent of host byte order.
    [[nodiscard]] static bool ReadTargetThunk(
            GuestAddress address, std::uint64_t& target, void* opaque) noexcept {
        const auto* memory = static_cast<const GuestMemoryAccess*>(opaque);
        target = 0;
        if (!memory) return false;
        std::array<std::byte, sizeof(target)> bytes{};
        if (!memory->Read(address, bytes)) return false;

        for (std::size_t index = 0; index < bytes.size(); ++index) {
            target |= static_cast<std::uint64_t>(std::to_integer<std::uint8_t>(bytes[index]))
                << (index * 8);
        }
        return true;
    }
};

static_assert(sizeof(GuestAddress) == sizeof(std::uint64_t));
static_assert(sizeof(GuestMemoryObjectId) == sizeof(std::uint64_t));

} // namespace winand::guest
