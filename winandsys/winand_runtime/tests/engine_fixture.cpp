#include "android_engine.h"

#ifdef WINAND_TEST_ELF_ENGINE
#include "elf_image.h"
#include <memory>
#endif
#include <string_view>

namespace {

#ifdef WINAND_TEST_ELF_ENGINE
void* ResolveBionic(std::string_view name) {
    if (name != "strlcpy" && name != "getauxval" && name != "hypot" && name != "fmaf" &&
        name != "AStatsEvent_obtain" && name != "AStatsEvent_writeInt64" &&
        name != "AStatsEvent_writeString" &&
        name != "AStatsEvent_write" && name != "AStatsEvent_release" &&
        name != "isalpha" && name != "tolower_l" && name != "_ctype_" &&
        name != "stdin" && name != "stdout" && name != "stderr" && name != "__sF" &&
        name != "fileno" && name != "fflush" && name != "vsnprintf" &&
        name != "snprintf" && name != "fprintf" && name != "fopen" && name != "fclose" &&
        name != "sscanf" && name != "vsscanf" && name != "memset" &&
        name != "printf" && name != "rand_r" && name != "swprintf" && name != "asprintf" &&
        name != "strtoimax" && name != "strcpy" && name != "strcat" && name != "free" &&
        name != "setjmp" && name != "longjmp" && name != "__cfi_slowpath")
        return nullptr;
    // BIONIC_API exports this function with the guest System V convention.
    const auto bionic = GetModuleHandleW(L"libbionic-win.dll");
    return bionic ? reinterpret_cast<void*>(GetProcAddress(bionic, name.data())) : nullptr;
}

struct NativeGuest {
    winand::elf::Image image;
    bool has_window = false;
    bool preview = false;
};
#endif

int WINAPI Start(const WinAndGuestV1* guest, void** session, wchar_t*, std::uint32_t) {
    if (guest->package_count != 1)
        return 91;
    const auto& package = guest->packages[0];
#ifdef WINAND_TEST_ELF_ENGINE
    if (std::wstring_view(package.name) == L"fixture.so") {
        try {
            const bool preview = guest->argc == 1 && std::wstring_view(guest->argv[0]) == L"--preview";
            *session = new NativeGuest{winand::elf::Image(
                {static_cast<const char*>(package.data), static_cast<size_t>(package.size)}, ResolveBionic),
                false, preview};
            return 0;
        } catch (...) {
            return 94;
        }
    }
#endif
    return std::wstring_view(package.name) == L"base.apk" && package.size == 4 &&
        std::string_view(static_cast<const char*>(package.data), 4) == "base" ? 42 : 92;
}

void WINAPI Surface(void* session, const WinAndSurfaceV1* surface) {
#ifdef WINAND_TEST_ELF_ENGINE
    static_cast<NativeGuest*>(session)->has_window = surface && surface->window && surface->dxgi_swap_chain;
#endif
}
void WINAPI Activity(void*, WinAndActivityV1) {}
void WINAPI Input(void*, const WinAndInputV1*) {}
int WINAPI Frame(void* session) {
#ifdef WINAND_TEST_ELF_ENGINE
    const auto& guest = *static_cast<NativeGuest*>(session);
    using Answer = int (__attribute__((sysv_abi)) *)(int, int);
    const auto answer = reinterpret_cast<Answer>(guest.image.FindFunction("fixture_answer"));
    if (!guest.has_window || !answer) return 95;
    const int result = answer(3, 5);
    return guest.preview && result == 42 ? 0 : result;
#else
    return 0;
#endif
}
void WINAPI Stop(void* session) {
#ifdef WINAND_TEST_ELF_ENGINE
    delete static_cast<NativeGuest*>(session);
#endif
}

const WinAndAndroidEngineV1 engine{sizeof(engine), Start, Surface, Activity, Input, Frame, Stop};

} // namespace

extern "C" __declspec(dllexport) const WinAndAndroidEngineV1* WINAPI WinAndGetAndroidEngineV1() {
    return &engine;
}
