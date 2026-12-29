#include <array>
#include <cstdlib>
#include <cwchar>
#include <fstream>
#include <string>
#include <string_view>

namespace {

std::wstring environment_variable(const wchar_t* name) {
    wchar_t* value = nullptr;
    size_t length = 0;
    if (_wdupenv_s(&value, &length, name) != 0 || !value) return {};
    std::wstring result(value);
    std::free(value);
    return result;
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc != 4 || std::wstring_view(argv[1]) != L"--capture-bundle")
        return 2;

    const auto calls = environment_variable(L"WINAND_FAKE_BUNDLE_CALLS");
    if (!calls.empty()) {
        std::ofstream log(calls, std::ios::binary | std::ios::app);
        log.put('x');
        if (!log) return 3;
    }
    if (environment_variable(L"WINAND_FAKE_BUNDLE_FAIL") == L"1")
        return 7;

    unsigned version = 10;
    const auto version_text = environment_variable(L"WINAND_FAKE_BUNDLE_VERSION");
    if (!version_text.empty())
        version = static_cast<unsigned>(std::wcstoul(version_text.c_str(), nullptr, 10));
    std::array<unsigned char, 128> bundle{};
    bundle[0] = 'W';
    bundle[1] = 'F';
    bundle[2] = 'B';
    bundle[3] = '1';
    for (unsigned i = 0; i < 4; ++i)
        bundle[4 + i] = static_cast<unsigned char>(version >> (i * 8));

    std::ofstream output(argv[3], std::ios::binary | std::ios::trunc);
    output.write(reinterpret_cast<const char*>(bundle.data()),
                 static_cast<std::streamsize>(bundle.size()));
    return output ? 0 : 4;
}
