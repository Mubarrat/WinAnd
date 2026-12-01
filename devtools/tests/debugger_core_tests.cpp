#include "dap_framing.h"
#include "debug_values.h"
#include "thread_registry.h"
#include "elf_symbols.h"
#include "elf_debug_mapping.h"
#include "source_paths.h"
#include <fstream>

#include <iostream>
#include <limits>
#include <stdexcept>
#include <vector>

using namespace winand::devtools;

namespace {
void Check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}
void Framing() {
    DapFraming codec;
    std::string payload;
    const auto first = DapFraming::Encode("{\"x\":1}"), second = DapFraming::Encode("{\"x\":2}");
    for (size_t i = 0; i < first.size(); ++i) {
        Check(codec.Append(std::string_view(first).substr(i,1)), "Append fragment");
        Check(codec.Next(payload) == (i+1 == first.size() ? InputState::Ready : InputState::Waiting), "Fragment state");
    }
    Check(payload == "{\"x\":1}", "Fragmented payload");
    Check(codec.Append(first+second), "Append multiple packets");
    Check(codec.Next(payload) == InputState::Ready && payload == "{\"x\":1}", "First packet");
    Check(codec.Next(payload) == InputState::Ready && payload == "{\"x\":2}" && codec.Empty(), "Second packet");
    for (auto malformed : {"Content-Length: 0\r\n\r\n", "Content-Length: -1\r\n\r\n", "Content-Length: 1048577\r\n\r\n", "Content-Length: 1\r\nContent-Length: 1\r\n\r\na", "Content-Length: 2x\r\n\r\nab"}) {
        DapFraming invalid; Check(invalid.Append(malformed), "Append invalid header");
        Check(invalid.Next(payload) == InputState::Invalid && !invalid.Append("x"), "Reject malformed header");
    }
    DapFraming oversized; Check(!oversized.Append(std::string(2*1024*1024,'x')), "Bound input buffer");
}
void Values() {
    Check(ParseAddress(L"0xffffffffffffffff") == UINT64_MAX && !ParseAddress(L"0x10000000000000000"), "Exact 64-bit address");
    Check(OffsetAddress(10,-10) == 0 && !OffsetAddress(10,-11) && !OffsetAddress(UINT64_MAX,1) && !OffsetAddress(1,.5), "Address overflow");
    for (const auto& bytes : {std::string{}, std::string("a"), std::string("ab"), std::string("abc"), std::string("\0\xff\x80",3)})
        Check(DecodeBase64(EncodeBase64(bytes),100) == bytes, "Base64 round trip");
    Check(!DecodeBase64(L"AB==",10) && !DecodeBase64(L"A===",10) && !DecodeBase64(L"YWJj",2), "Invalid Base64");
    Check(ParseScalarBits(L"-128",ScalarKind::Signed,8) == 128 && !ParseScalarBits(L"128",ScalarKind::Signed,8), "Signed range");
    Check(ParseScalarBits(L"0xffffffffffffffff",ScalarKind::Unsigned,64) == UINT64_MAX && !ParseScalarBits(L"-1",ScalarKind::Unsigned,32), "Unsigned range");
    Check(ParseScalarBits(L"true",ScalarKind::Boolean,8) == 1 && !ParseScalarBits(L"2",ScalarKind::Boolean,8), "Boolean range");
    const ValueLookup lookup = [](std::wstring_view name) -> std::optional<std::wstring> { if (name == L"x") return L"-3"; if (name == L"ready") return L"true"; return {}; };
    Check(EvaluateCondition(L"x < -2",lookup) == true && EvaluateCondition(L"x >= 0",lookup) == false, "Signed comparison");
    Check(EvaluateCondition(L"ready",lookup) == true && EvaluateCondition(L"!ready",lookup) == false && !EvaluateCondition(L"f()",lookup), "No target evaluation");
    BreakpointPolicy bp{L"x == -3",L"%2",L"x={x}, {{literal}}",0,true};
    Check(bp.Valid() && !bp.Hit(lookup).stop, "First hit filtered");
    const auto second = bp.Hit(lookup); Check(!second.stop && second.output == L"x=-3, {literal}", "Second hit logpoint");
    BreakpointPolicy unknown{L"missing == 1",L"",L"",0,false}; Check(unknown.Hit(lookup).stop, "Condition errors stop rather than silently continue");
    BreakpointPolicy invalid; invalid.hit_condition = L"%0"; Check(!invalid.Valid(), "Zero modulo rejected");
}
void Sources() {
    SourcePaths paths;
    paths.Add(L"F:\\1\\vctools", L"C:/sources");
    paths.Add(L"F:/1/vctools/crt", L"C:/crt");
    Check(paths.Map(L"f:\\1\\vctools\\\\crt\\file.cpp") == L"C:/crt/file.cpp", "Longest component source mapping");
    Check(paths.Map(L"C:/crt/file.cpp",true) == L"F:/1/vctools/crt/file.cpp", "Reverse source mapping");
    Check(paths.Map(L"F:/1/vctools2/file.cpp") == L"F:/1/vctools2/file.cpp", "No partial prefix mapping");
    SourcePaths ambiguous; ambiguous.Add(L"F:/a",L"C:/src"); ambiguous.Add(L"F:/b",L"C:/src");
    Check(ambiguous.Map(L"C:/src/file.cpp",true).empty(), "Ambiguous reverse mapping is rejected");
    const auto actual = std::filesystem::absolute(std::filesystem::path(__FILE__));
    Check(paths.Existing(actual.wstring()).has_value(), "Existing source resolves");
    Check(!paths.Existing((actual.parent_path() / L"not-a-real-source.cpp").wstring()), "Missing source not advertised");
}
void Threads() {
    ThreadRegistry registry;
    const auto native = registry.Register(DebugBackend::Native,0x123), java = registry.Register(DebugBackend::Java,0x123);
    Check(native != java && registry.Register(DebugBackend::Native,0x123) == native, "Distinct native/Java identities");
    Check(registry.Lookup(java)->backend == DebugBackend::Java && registry.Lookup(java)->id == 0x123, "Lookup backend");
    registry.Clear(DebugBackend::Native);
    Check(!registry.Lookup(native) && registry.Lookup(java) && registry.Register(DebugBackend::Native,0x123) != native, "Expired IDs not reused");
    Check(!registry.Lookup(1.5) && !registry.Lookup(-1) && !registry.Lookup(std::numeric_limits<double>::infinity()), "Invalid IDs");
}
void Put(std::vector<char>& bytes,size_t pos,uint64_t value,unsigned size) {
    for (unsigned i=0;i<size;++i) bytes.at(pos+i)=static_cast<char>(value>>(i*8));
}
void Elf() {
    using namespace winand::debug_mapping;
    const auto mapping = Parse(Load(0x100000,0x1000,"C:/test/\xc3\xa9.so"));
    Check(mapping && mapping->load && mapping->base == 0x100000 && mapping->size == 0x1000 && mapping->path == "C:/test/\xc3\xa9.so", "ELF mapping envelope");
    Check(Parse(Unload(0x100000)) && !Parse(Unload(0x100000))->load && !Parse("WINAND_ELF_V1 L ffffffffffffffff 2 61"), "ELF unload/overflow");
    Check(!Parse("WINAND_ELF_V1 L 10 20 00") && !Parse("WINAND_ELF_V1 L 10 20 gg"), "Invalid mapping path");
    // ELF64 header, null section, SYMTAB, STRTAB, and two synthetic entries.
    std::vector<char> bytes(320,'\0'); bytes[0]='\x7f'; bytes[1]='E'; bytes[2]='L'; bytes[3]='F'; bytes[4]=2; bytes[5]=1;
    Put(bytes,18,62,2); Put(bytes,40,64,8); Put(bytes,58,64,2); Put(bytes,60,3,2);
    Put(bytes,128+4,2,4); Put(bytes,128+24,256,8); Put(bytes,128+32,48,8); Put(bytes,128+40,2,4); Put(bytes,128+56,24,8);
    Put(bytes,192+4,3,4); Put(bytes,192+24,304,8); Put(bytes,192+32,5,8);
    Put(bytes,280,1,4); Put(bytes,284,2,1); Put(bytes,286,1,2); Put(bytes,288,0x200,8); Put(bytes,296,0x10,8);
    bytes[305]='f'; bytes[306]='o'; bytes[307]='o';
    const auto symbols = ElfSymbols::Parse(bytes);
    Check(symbols.Address("foo") == 0x200 && symbols.Name(0x20f) == "foo" && !symbols.Name(0x210), "ELF function index");
    bytes.resize(270); bool rejected=false;
    try { (void)ElfSymbols::Parse(bytes); } catch (const std::exception&) { rejected=true; }
    Check(rejected,"Truncated ELF rejected");
}
} // namespace

int main() {
    try { Framing(); Values(); Sources(); Threads(); Elf(); std::cout << "Debugger core tests passed\n"; return 0; }
    catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
