#include "zip_inflate.h"

#include <array>
#include <cstdint>
#include <stdexcept>

namespace winand::cli {
namespace {

[[noreturn]] void Invalid() {
    throw std::runtime_error("Invalid ZIP deflate stream");
}

class Bits {
public:
    explicit Bits(std::span<const char> bytes) : bytes_(bytes) {}

    unsigned Read(unsigned count) {
        while (available_ < count) {
            if (bytes_.empty())
                Invalid();
            buffer_ |= unsigned(static_cast<unsigned char>(bytes_.front())) << available_;
            available_ += 8;
            bytes_ = bytes_.subspan(1);
        }
        const auto value = buffer_ & ((1U << count) - 1);
        buffer_ >>= count;
        available_ -= count;
        return value;
    }

    void Align() { Read(available_ % 8); }

private:
    std::span<const char> bytes_;
    unsigned buffer_ = 0;
    unsigned available_ = 0;
};

class Huffman {
public:
    explicit Huffman(std::span<const unsigned> lengths) {
        for (const auto length : lengths) {
            if (length > 15)
                Invalid();
            if (length)
                ++counts_[length];
        }
        auto available = 1;
        for (size_t length = 1; length < counts_.size(); ++length) {
            available = 2 * available - static_cast<int>(counts_[length]);
            if (available < 0)
                Invalid();
        }
        std::array<unsigned, 16> position{};
        for (size_t length = 1; length < position.size(); ++length)
            position[length] = position[length - 1] + counts_[length - 1];
        for (size_t symbol = 0; symbol < lengths.size(); ++symbol) {
            if (lengths[symbol])
                symbols_[position[lengths[symbol]]++] = static_cast<unsigned>(symbol);
        }
    }

    unsigned Decode(Bits& bits) const {
        unsigned code = 0;
        unsigned first = 0;
        unsigned index = 0;
        for (size_t length = 1; length < counts_.size(); ++length) {
            code = (code << 1) | bits.Read(1);
            const auto count = counts_[length];
            if (code >= first && code - first < count)
                return symbols_[index + code - first];
            index += count;
            first = (first + count) << 1;
        }
        Invalid();
    }

private:
    std::array<unsigned, 16> counts_{};
    std::array<unsigned, 288> symbols_{};
};

void DecodeBlock(Bits& bits, const Huffman& literals, const Huffman& distances,
                 std::vector<char>& output, size_t size) {
    constexpr unsigned lengths[] = {
        3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,35,43,51,59,67,83,99,115,131,163,195,227,258
    };
    constexpr unsigned offsets[] = {
        1,2,3,4,5,7,9,13,17,25,33,49,65,97,129,193,257,385,513,769,1025,1537,2049,3073,
        4097,6145,8193,12289,16385,24577
    };
    for (;;) {
        const auto code = literals.Decode(bits);
        if (code == 256)
            return;
        if (code < 256) {
            if (output.size() == size)
                Invalid();
            output.push_back(static_cast<char>(code));
            continue;
        }
        const auto index = code - 257;
        if (index >= std::size(lengths))
            Invalid();
        const auto length = lengths[index] + bits.Read(index < 8 || index == 28 ? 0 : (index - 4) / 4);
        const auto distance = distances.Decode(bits);
        if (distance >= std::size(offsets))
            Invalid();
        const auto offset = offsets[distance] + bits.Read(distance < 4 ? 0 : distance / 2 - 1);
        if (offset > output.size() || length > size - output.size())
            Invalid();
        for (unsigned byte = 0; byte < length; ++byte) {
            const char value = output[output.size() - offset];
            output.push_back(value);
        }
    }
}

void DynamicBlock(Bits& bits, std::vector<char>& output, size_t size) {
    const auto literals = bits.Read(5) + 257;
    const auto distances = bits.Read(5) + 1;
    const auto code_count = bits.Read(4) + 4;
    constexpr unsigned order[] = {16,17,18,0,8,7,9,6,10,5,11,4,12,3,13,2,14,1,15};
    std::array<unsigned, 19> code_lengths{};
    for (unsigned index = 0; index < code_count; ++index)
        code_lengths[order[index]] = bits.Read(3);
    const Huffman codes(code_lengths);
    std::array<unsigned, 320> lengths{};
    for (unsigned index = 0; index < literals + distances;) {
        const auto token = codes.Decode(bits);
        if (token <= 15) {
            lengths[index++] = token;
            continue;
        }
        if (token == 16 && index == 0)
            Invalid();
        const auto count = token == 16 ? bits.Read(2) + 3 :
                           token == 17 ? bits.Read(3) + 3 : bits.Read(7) + 11;
        if (count > literals + distances - index)
            Invalid();
        const auto value = token == 16 ? lengths[index - 1] : 0;
        for (unsigned item = 0; item < count; ++item)
            lengths[index++] = value;
    }
    const std::span<const unsigned> tree(lengths);
    DecodeBlock(bits, Huffman(tree.first(literals)), Huffman(tree.subspan(literals, distances)), output, size);
}

} // namespace

std::vector<char> InflateZipMember(std::span<const char> compressed, size_t size) {
    Bits bits(compressed);
    std::vector<char> output;
    // Decode before allocating large buffers based on a ZIP header's size.
    output.reserve(size < 1024 * 1024 ? size : 1024 * 1024);
    bool last = false;
    while (!last) {
        last = bits.Read(1) != 0;
        switch (bits.Read(2)) {
        case 0: {
            bits.Align();
            const auto length = bits.Read(16);
            if ((length ^ bits.Read(16)) != 0xffff || length > size - output.size())
                Invalid();
            for (unsigned index = 0; index < length; ++index)
                output.push_back(static_cast<char>(bits.Read(8)));
            break;
        }
        case 1: {
            std::array<unsigned, 288> literals;
            std::array<unsigned, 32> distances;
            for (size_t index = 0; index < literals.size(); ++index)
                literals[index] = index < 144 ? 8 : index < 256 ? 9 : index < 280 ? 7 : 8;
            distances.fill(5);
            DecodeBlock(bits, Huffman(literals), Huffman(distances), output, size);
            break;
        }
        case 2: DynamicBlock(bits, output, size); break;
        default: Invalid();
        }
    }
    if (output.size() != size)
        Invalid();
    return output;
}

} // namespace winand::cli
