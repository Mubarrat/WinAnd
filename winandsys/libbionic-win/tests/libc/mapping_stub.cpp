#include "libc/vfs/mapping.h"

namespace bionic::vfs {

// Test-only stand-in: the real registry lives in mman.cpp inside the DLL.
// Exposing /proc/self/maps content is covered through the DLL itself; here
// an empty registry exercises the visibility gating without guest regions.
std::vector<MappingRegion> mapping_regions() {
    return {};
}

int name_anonymous_mapping(uintptr_t, size_t, const char*) {
    return 0;
}

} // namespace bionic::vfs
