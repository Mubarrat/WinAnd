#pragma once

#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace winand::elf {

// Loads a trusted x86-64 ELF shared object. The optional resolver supplies
// System V function addresses for named imports. TLS and constructors remain unsupported.
class Image {
public:
    using ResolveFunction = void* (*)(std::string_view);
    explicit Image(std::span<const char> file, ResolveFunction resolve = nullptr);
    ~Image();
    Image(const Image&) = delete;
    Image& operator=(const Image&) = delete;

    void* FindFunction(std::string_view name) const;

private:
    void* memory_ = nullptr;
    std::vector<std::pair<std::string, void*>> functions_;
};

} // namespace winand::elf
