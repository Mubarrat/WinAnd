#include "jadx_source_index.h"
#include <chrono>
#include <fstream>
#include <iostream>
#include <stdexcept>

using namespace winand::devtools;
namespace { void Check(bool value,const char* message) { if (!value) throw std::runtime_error(message); } }
int main() {
    try {
        const auto root=std::filesystem::temp_directory_path()/("winand-jadx-index-"+std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        std::filesystem::create_directories(root);
        struct Cleanup { std::filesystem::path root; ~Cleanup(){std::error_code ec;std::filesystem::remove_all(root,ec);} } cleanup{root};
        std::ofstream(root/"class-1.java") << "class Demo {\n}\n";
        const auto index=root/"index.tsv";
        std::ofstream(index) << "WINAND_JADX_SOURCE_V1\nLDemo;\tclass-1.java\t8\t1\nLDemo;\tclass-1.java\t9\t1\nLDemo;\tclass-1.java\t9\t2\n";
        const auto parsed=JadxSourceIndex::Read(index);
        const auto location=parsed.Find(L"LDemo;",8);
        Check(location && location->line==1 && JadxSourceIndex::Source(location->path).starts_with(L"class Demo"),"Read-only mapped source");
        Check(!parsed.Find(L"LDemo;",9) && !parsed.Find(L"LUnknown;",8),"Reject ambiguous and unknown source mapping");
        std::ofstream(index) << "WINAND_JADX_SOURCE_V1\nLDemo;\tclass-../evil.java\t8\t1\n";
        bool rejected=false;try{JadxSourceIndex::Read(index);}catch(const std::exception&){rejected=true;}
        Check(rejected,"Reject unsafe file paths");
        std::cout<<"JADX source index tests passed\n";return 0;
    }catch(const std::exception& failure){std::cerr<<failure.what()<<'\n';return 1;}
}
