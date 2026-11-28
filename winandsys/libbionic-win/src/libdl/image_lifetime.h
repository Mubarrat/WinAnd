#pragma once

#include <cstdint>
#include <memory>

namespace bionic {
std::shared_ptr<const void> pin_elf_image(std::uintptr_t address);
}
