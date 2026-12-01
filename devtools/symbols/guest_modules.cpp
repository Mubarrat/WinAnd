#include "live_capture.h"
#include "elf_debug_mapping.h"
#include "encoding.h"

namespace winand::devtools {

const ElfSymbols* LiveCapture::GuestSymbols(const GuestModule& module) const {
    if (!module.attempted) {
        module.attempted = true;
        try { module.symbols = ElfSymbols::Load(module.path); }
        catch (const std::exception&) {} // A stripped/unavailable symbol file is not a debugger error.
    }
    return module.symbols ? &*module.symbols : nullptr;
}

bool LiveCapture::HandleGuestMapping(const DEBUG_EVENT& event) {
    const auto& data = event.u.DebugString;
    // The runtime sends an ASCII envelope using OutputDebugStringA.
    if (data.fUnicode || !data.nDebugStringLength || data.nDebugStringLength > 16501) return false;
    std::string bytes(data.nDebugStringLength,'\0');
    SIZE_T got = 0;
    if (!::ReadProcessMemory(process_,data.lpDebugStringData,bytes.data(),bytes.size(),&got) || got != bytes.size()) return false;
    if (!bytes.empty() && bytes.back() == '\0') bytes.pop_back();
    const auto mapping = winand::debug_mapping::Parse(bytes);
    if (!mapping) return false;
    if (mapping->load) {
        if (guest_modules_.size() >= 4096 && !guest_modules_.count(mapping->base)) return false;
        MEMORY_BASIC_INFORMATION info{};
        if (!::VirtualQueryEx(process_,reinterpret_cast<void*>(mapping->base),&info,sizeof(info)) ||
            reinterpret_cast<DWORD64>(info.AllocationBase) != mapping->base || info.Type != MEM_PRIVATE) return false;
        std::filesystem::path path;
        try { path = std::filesystem::path(winand::utf16(mapping->path)); } catch (const std::exception&) { return false; }
        const auto root = path.root_name().wstring();
        // Do not follow a debuggee-supplied UNC/device path to a network or device.
        if (!path.is_absolute() || root.size() != 2 || root[1] != L':') return false;
        guest_modules_.insert_or_assign(mapping->base,GuestModule{mapping->size,path.wstring()});
    } else {
        const auto module = guest_modules_.find(mapping->base);
        if (module == guest_modules_.end()) return false;
        for (auto it = source_breakpoints_.begin(); it != source_breakpoints_.end();) {
            if (it->first < module->first || it->first - module->first >= module->second.size) { ++it; continue; }
            // The unload notification is sent before releasing the image.
            if (it->first != rearm_address_) {
                auto* address = reinterpret_cast<void*>(it->first);
                if (!::WriteProcessMemory(process_,address,&it->second.byte,1,nullptr)) { ++it; continue; }
                ::FlushInstructionCache(process_,address,1);
            } else { rearm_address_ = 0; rearm_thread_ = 0; ReleaseRearmThreads(); }
            it = source_breakpoints_.erase(it);
        }
        guest_modules_.erase(module);
    }
    return true;
}

} // namespace winand::devtools
