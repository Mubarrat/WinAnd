#pragma once

#include <string>

namespace winand::runtime {

// Installs a fail-closed hook on stock ART's local JitMemoryRegion::CommitCode
// implementation. The caller must resolve the symbol from the same verified
// ELF image that owns mapped_commit_code.
bool InstallArtJitPublicationAdapter(void* mapped_commit_code,
                                    std::string& error);

} // namespace winand::runtime
