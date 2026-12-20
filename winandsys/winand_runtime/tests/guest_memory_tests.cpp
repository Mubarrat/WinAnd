#include "winand/guest_instruction_translation.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdlib>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <span>

namespace {

struct MemoryFixture final {
    static constexpr std::uint64_t kBase = 0x100000;
    std::array<std::byte, 16> bytes{};
    winand::guest::GuestMemoryIdentity identity{42, 0x3000, 7};
};

bool ReadBytes(void* context, std::uint64_t address,
               std::span<std::byte> destination) noexcept {
    auto& memory = *static_cast<MemoryFixture*>(context);
    if (address < MemoryFixture::kBase) return false;
    const auto offset = address - MemoryFixture::kBase;
    if (offset > memory.bytes.size() ||
        destination.size() > memory.bytes.size() - static_cast<std::size_t>(offset))
        return false;
    std::copy_n(memory.bytes.begin() + static_cast<std::ptrdiff_t>(offset),
                destination.size(), destination.begin());
    return true;
}

bool WriteBytes(void* context, std::uint64_t address,
                std::span<const std::byte> source) noexcept {
    auto& memory = *static_cast<MemoryFixture*>(context);
    if (address < MemoryFixture::kBase) return false;
    const auto offset = address - MemoryFixture::kBase;
    if (offset > memory.bytes.size() ||
        source.size() > memory.bytes.size() - static_cast<std::size_t>(offset))
        return false;
    std::copy(source.begin(), source.end(),
              memory.bytes.begin() + static_cast<std::ptrdiff_t>(offset));
    return true;
}

bool QueryIdentity(void* context, std::uint64_t address, std::size_t length,
                   winand::guest::GuestMemoryIdentity& identity) noexcept {
    auto& memory = *static_cast<MemoryFixture*>(context);
    if (address < MemoryFixture::kBase) return false;
    const auto offset = address - MemoryFixture::kBase;
    if (offset > memory.bytes.size() ||
        length > memory.bytes.size() - static_cast<std::size_t>(offset))
        return false;
    identity = memory.identity;
    identity.backing_offset += offset;
    return true;
}

void require(bool condition, const char* message) {
    if (condition) return;
    std::cerr << message << '\n';
    std::exit(1);
}

void guest_memory_view_checks_bounds_and_preserves_identity_semantics() {
    using namespace winand::guest;

    MemoryFixture fixture;
    GuestMemoryAccess memory{
        &fixture,
        &ReadBytes,
        &WriteBytes,
        &QueryIdentity,
    };

    constexpr std::uint64_t expected = 0x8877665544332211;
    std::memcpy(fixture.bytes.data() + 4, &expected, sizeof(expected));
    std::uint64_t actual = 0;
    require(GuestMemoryAccess::ReadTargetThunk(
                MemoryFixture::kBase + 4, actual, &memory) && actual == expected,
            "guest memory target adapter did not read the expected qword");

    const std::array<std::byte, 3> update{
        std::byte{0x12}, std::byte{0x34}, std::byte{0x56}};
    require(memory.Write(MemoryFixture::kBase + 1, update),
            "guest memory write callback failed for an in-range write");
    std::array<std::byte, 3> readback{};
    require(memory.Read(MemoryFixture::kBase + 1, readback) && readback == update,
            "guest memory read did not observe the preceding write");

    GuestMemoryIdentity identity{};
    require(memory.QueryIdentity(MemoryFixture::kBase + 2, 4, identity),
            "guest memory identity query failed for an in-range request");
    require(IsValidGuestMemoryIdentity(identity) && identity.object_id == 42 &&
            identity.backing_offset == 0x3002 && identity.object_generation == 7,
            "guest memory identity query returned incorrect provenance");

    const GuestMemoryIdentity other_alias{42, 0x5002, 7};
    const GuestMemoryIdentity next_generation{42, 0x3002, 8};
    require(SameGuestBackingObject(identity, other_alias),
            "shared aliases were not recognized as the same backing object");
    require(!SameGuestSourceRange(identity, other_alias),
            "different backing offsets were treated as the same source range");
    require(!SameGuestSourceRange(identity, next_generation),
            "different source generations were treated as the same source range");

    require(!memory.Read(MemoryFixture::kBase + fixture.bytes.size(), readback),
            "guest memory read accepted an out-of-range request");
    require(!memory.Write(MemoryFixture::kBase + fixture.bytes.size(), update),
            "guest memory write accepted an out-of-range request");
    identity = {1, 2, 3};
    require(!memory.QueryIdentity(MemoryFixture::kBase + fixture.bytes.size(), 1, identity) &&
            identity.object_id == 0 && identity.backing_offset == 0 &&
            identity.object_generation == 0,
            "failed identity query did not clear its output");
    require(!memory.Read(UINT64_MAX, readback),
            "guest memory read accepted an overflowing address range");
}

void guest_execution_context_uses_the_x64_register_encoding() {
    using namespace winand::guest;

    static_assert(sizeof(GuestAddress) == sizeof(std::uint64_t));
    GuestRegisterContext registers{};
    registers[GuestGpr::rax] = 0x1111;
    registers[GuestGpr::rsp] = 0x5555;
    registers[GuestGpr::r15] = 0xffff;
    require(registers.general[0] == 0x1111 && registers.general[4] == 0x5555 &&
            registers.general[15] == 0xffff,
            "typed guest GPR access did not match x86-64 encoding order");

    GuestExecutionContext context{};
    context.registers = registers;
    context.rip = 0x7fff12345678;
    context.rflags = 0x202;
    require(context.registers[GuestGpr::rax] == 0x1111 &&
            context.registers[GuestGpr::rsp] == 0x5555 &&
            context.registers[GuestGpr::r15] == 0xffff &&
            context.rip == 0x7fff12345678 && context.rflags == 0x202,
            "guest execution snapshot did not preserve architectural state");
    require(GuestExecutionContext{}.rflags == 0x2,
            "default guest RFLAGS did not set the architectural reserved bit");
}

} // namespace

int main() {
    guest_execution_context_uses_the_x64_register_encoding();
    guest_memory_view_checks_bounds_and_preserves_identity_semantics();
    std::cout << "guest memory access contract passed\n";
    return 0;
}
