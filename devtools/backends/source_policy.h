#pragma once

#include <algorithm>
#include <cwctype>
#include <filesystem>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace winand::devtools {

inline std::wstring SourceKey(std::wstring_view path) {
    std::wstring key(path);
    for (auto& ch : key) ch = ch == L'\\' ? L'/' : static_cast<wchar_t>(std::towlower(ch));
    return key;
}

inline bool SourceExists(const std::filesystem::path& path) {
    std::error_code error;
    return !path.empty() && std::filesystem::is_regular_file(path,error);
}

inline bool ExternalSource(std::wstring_view path, std::wstring_view function) {
    const auto file = SourceKey(path), name = SourceKey(function);
    for (const auto* part : {L"/vctools/crt/", L"/vctools/stl/", L"/vc/tools/msvc/",
                             L"/windows kits/", L"/ucrt/", L"/vcstartup/", L"/microsoft visual studio/"})
        if (file.find(part) != file.npos) return true;
    for (const auto* prefix : {L"std::", L"__scrt_", L"__acrt_", L"__vcrt_", L"_initterm", L"__tmaincrtstartup",
                               L"winmaincrtstartup", L"wwinmaincrtstartup", L"maincrtstartup", L"wmaincrtstartup",
                               L"basethreadinitthunk", L"rtluserthreadstart"})
        if (name.starts_with(prefix)) return true;
    return path.empty();
}

// Use LLDB's built-in source stepping rules, never auto-continue a stop:
// explicit breakpoints, exceptions, pause and instruction steps retain priority.
inline std::vector<std::wstring> SourceStepCommands(bool just_my_code) {
    const std::wstring prefix = L"settings set target.process.thread.";
    const auto flag = just_my_code ? L"true" : L"false";
    std::vector<std::wstring> commands{
        prefix + L"step-in-avoid-nodebug " + flag,
        prefix + L"step-out-avoid-nodebug " + flag,
        prefix + L"step-avoid-regexp " + (just_my_code ?
            L"'^(std::|__scrt_|__acrt_|__vcrt_|_initterm|__tmainCRTStartup|invoke_main$|(__)?(w?WinMain|w?main)CRTStartup|BaseThreadInitThunk|RtlUserThreadStart)'" : L"'^$'"),
        L"settings clear target.process.thread.step-avoid-libraries"};
    if (just_my_code)
        commands.push_back(prefix + L"step-avoid-libraries ntdll.dll ntdllmp.dll kernel32.dll KernelBase.dll ucrtbase.dll ucrtbased.dll msvcrt.dll msvcp140.dll msvcp140d.dll vcruntime140.dll vcruntime140d.dll vcruntime140_1.dll vcruntime140_1d.dll");
    return commands;
}

class ExternalSources {
public:
    void AddRoot(const std::filesystem::path& root) {
        std::error_code error;
        if (!root.is_absolute() || !std::filesystem::is_directory(root,error) || roots_.size() >= 256) return;
        const auto key = SourceKey(root.lexically_normal().wstring());
        if (std::none_of(roots_.begin(),roots_.end(),[&](const auto& p) { return SourceKey(p.wstring()) == key; }))
            roots_.push_back(root.lexically_normal());
    }
    void AddChildren(const std::filesystem::path& root) {
        std::error_code error;
        size_t count = 0;
        for (std::filesystem::directory_iterator it(root,error),end; !error && it != end && count++ < 128; it.increment(error))
            AddRoot(it->path());
    }
    // Known installed layouts, not a recursive disk scan and never a basename-only match.
    std::vector<std::filesystem::path> Candidates(std::wstring_view recorded) const {
        const auto normalized = SourceKey(recorded);
        std::vector<std::wstring> suffixes;
        const auto suffix = [&](std::wstring_view marker, std::wstring_view prefix) {
            const auto pos = normalized.rfind(marker);
            if (pos != normalized.npos) suffixes.push_back(std::wstring(prefix) + normalized.substr(pos + marker.size()));
        };
        suffix(L"/vcstartup/src/",L"crt/src/vcruntime/");
        suffix(L"/vcstartup/src/",L"crt/src/vcstartup/");
        suffix(L"/vctools/crt/vcstartup/src/",L"crt/src/");
        suffix(L"/vctools/crt/vcruntime/",L"crt/src/vcruntime/");
        suffix(L"/vctools/stl/inc/",L"include/");
        suffix(L"/stl/inc/",L"include/");
        suffix(L"/include/",L"include/");
        suffix(L"/ucrt/",L"ucrt/");
        suffix(L"/ucrt/",L"src/ucrt/");
        suffix(L"/shared/",L"shared/");
        suffix(L"/um/",L"um/");
        // SDK Include/<version> and Source/<version> roots already point
        // directly at their component directories. MSVC CRT trees differ by toolset.
        std::vector<std::filesystem::path> found;
        for (const auto& text : suffixes) {
            const std::filesystem::path relative(text);
            if (relative.empty() || relative.is_absolute() || relative.has_root_name() ||
                std::any_of(relative.begin(),relative.end(),[](const auto& p) { return p == L".." || p == L"."; })) continue;
            for (const auto& root : roots_) {
                const auto path = (root / relative).lexically_normal();
                if (!SourceExists(path)) continue;
                const auto key = SourceKey(path.wstring());
                if (std::none_of(found.begin(),found.end(),[&](const auto& p) { return SourceKey(p.wstring()) == key; })) found.push_back(path);
            }
        }
        return found;
    }
private:
    std::vector<std::filesystem::path> roots_;
};

} // namespace winand::devtools
