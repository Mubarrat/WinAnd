#include "android_engine.h"

#include <Windows.h>

#ifdef WINAND_TEST_ELF_ENGINE
#include "elf_image.h"
#include <memory>
#endif
#include <atomic>
#include <cstdint>
#include <string_view>
#include <vector>

namespace {

struct WakeTestSession {};
WakeTestSession wake_test_session;
std::atomic<LONG> wake_count{};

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
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::vector<std::uint32_t> pixels;
    unsigned frames = 0;
};
#endif

int WINAPI Start(const WinAndGuestV1* guest, void** session, wchar_t*, std::uint32_t) {
    if (guest->package_count != 1)
        return 91;
    if (std::wstring_view(guest->packages[0].name) == L"wake-test.apk") {
        *session = &wake_test_session;
        return 0;
    }
    if (guest->app_metadata && guest->app_metadata->package_id &&
        std::wstring_view(guest->app_metadata->package_id) == L"org.winand.fixture" &&
        guest->app_metadata->launcher_activity &&
        std::wstring_view(guest->app_metadata->launcher_activity) == L"org.winand.fixture.Main")
        return 43;
    const auto& package = guest->packages[0];
#ifdef WINAND_TEST_ELF_ENGINE
    if (std::wstring_view(package.name) == L"fixture.so") {
        try {
            const bool preview = guest->argc == 1 && std::wstring_view(guest->argv[0]) == L"--preview";
            *session = new NativeGuest{winand::elf::Image(
                {static_cast<const char*>(package.data), static_cast<size_t>(package.size)}, ResolveBionic),
                false, preview, 0, 0, {}, 0};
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
    auto& guest = *static_cast<NativeGuest*>(session);
    guest.has_window = surface && surface->window && surface->dxgi_swap_chain;
    guest.width = guest.has_window ? surface->width : 0;
    guest.height = guest.has_window ? surface->height : 0;
#endif
}
void WINAPI Activity(void*, WinAndActivityV1) {}
void WINAPI Input(void*, const WinAndInputV1*) {}
int WINAPI Frame(void* session, WinAndFrameV1* frame) {
    if (frame) *frame = {};
#ifdef WINAND_TEST_ELF_ENGINE
    auto& guest = *static_cast<NativeGuest*>(session);
    using Answer = int (__attribute__((sysv_abi)) *)(int, int);
    const auto answer = reinterpret_cast<Answer>(guest.image.FindFunction("fixture_answer"));
    if (!guest.has_window || !answer) return 95;
    const int result = answer(3, 5);
    if (!guest.preview && guest.frames == 0 && frame && guest.width && guest.height) {
        const auto pixel_count = static_cast<std::size_t>(guest.width) * guest.height;
        guest.pixels.assign(pixel_count, 0xff386bd1U);
        *frame = {guest.pixels.data(), pixel_count * sizeof(std::uint32_t),
            guest.width, guest.height, guest.width * 4U,
            WinAndPixelFormatV1::Bgra8};
        ++guest.frames;
        return 0;
    }
    return guest.preview && result == 42 ? 0 : result;
#else
    return 0;
#endif
}
void WINAPI Stop(void* session) {
    if (session == &wake_test_session) return;
#ifdef WINAND_TEST_ELF_ENGINE
    delete static_cast<NativeGuest*>(session);
#endif
}

void WINAPI Wake(void*) { wake_count.fetch_add(1, std::memory_order_relaxed); }

const WinAndAndroidEngineV1 engine{sizeof(engine), Start, Surface, Activity, Input, Frame, Stop};
const WinAndAndroidEngineV2 engine_v2{sizeof(engine_v2), &engine, Wake};

} // namespace

extern "C" __declspec(dllexport) const WinAndAndroidEngineV1* WINAPI WinAndGetAndroidEngineV1() {
    return &engine;
}

extern "C" __declspec(dllexport) const WinAndAndroidEngineV2* WINAPI WinAndGetAndroidEngineV2() {
    return &engine_v2;
}

extern "C" __declspec(dllexport) LONG WINAPI WinAndTestGetWakeCountV1() {
    return wake_count.load(std::memory_order_relaxed);
}
