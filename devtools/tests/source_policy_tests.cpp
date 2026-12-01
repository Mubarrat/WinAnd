#include "source_policy.h"

#include <fstream>
#include <iostream>
#include <stdexcept>

using namespace winand::devtools;
namespace {
void Check(bool condition) {
    if (!condition) throw std::runtime_error("Source policy regression");
}
}
int main(int argc,char** argv) {
    try {
        Check(argc == 2);
        const auto root = std::filesystem::absolute(argv[1]);
        std::filesystem::create_directories(root / "a/crt/src/vcruntime/startup");
        std::filesystem::create_directories(root / "b/crt/src/vcruntime/startup");
        std::filesystem::create_directories(root / "sdk/um");
        std::ofstream(root / "a/crt/src/vcruntime/startup/exe_common.inl") << "source";
        std::ofstream(root / "sdk/um/windows.h") << "header";
        std::filesystem::remove(root / "b/crt/src/vcruntime/startup/exe_common.inl");
        const auto path = LR"(F:\1\s\src\vctools\crt\vcstartup\src\startup\exe_common.inl)";
        ExternalSources sources;
        sources.AddRoot(root / "a");
        sources.AddRoot(root / "a"); // duplicate root
        sources.AddRoot(root / "sdk");
        Check(sources.Candidates(path).size() == 1);
        Check(sources.Candidates(L"C:/Windows Kits/10/Include/10.0.0.0/um/windows.h").size() == 1);
        Check(sources.Candidates(L"C:/unrelated/exe_common.inl").empty());
        Check(sources.Candidates(L"C:/vcstartup/src/../../secret").empty());
        Check(!SourceExists(root / "missing.cpp"));
        Check(!SourceExists(root / "a"));
        std::ofstream(root / "b/crt/src/vcruntime/startup/exe_common.inl") << "different source";
        sources.AddRoot(root / "b");
        Check(sources.Candidates(path).size() == 2);
        Check(ExternalSource(path,L"__scrt_common_main_seh"));
        Check(ExternalSource(L"F:/Projects/WinAnd/main.cpp",L"std::vector<int>::size"));
        Check(!ExternalSource(L"F:/Projects/WinAnd/main.cpp",L"wWinMain"));
        const auto mine = SourceStepCommands(true), all = SourceStepCommands(false);
        Check(mine.size() == 5 && all.size() == 4);
        Check(mine[0].ends_with(L"true") && mine[1].ends_with(L"true"));
        Check(all[0].ends_with(L"false") && all[1].ends_with(L"false"));
        Check(all[2].ends_with(L"'^$'"));
        Check(mine.back().find(L"winand_runtime.dll") == std::wstring::npos);
        std::cout << "Source policy tests passed\n";
        return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
