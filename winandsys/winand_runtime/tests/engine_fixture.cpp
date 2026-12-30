#include "android_engine.h"

#include <Windows.h>

#ifdef WINAND_TEST_ELF_ENGINE
#include "elf_image.h"
#include "guest_execution_admission_test_helpers.h"
#include <memory>
#endif
#ifdef WINAND_TEST_ANGLE
#include "angle_egl_bridge.h"
#include "elf_image.h"
#include "guest_execution_admission_test_helpers.h"
#include "art_guest_symbol_resolver.h"
#include <filesystem>
#include <fstream>
#endif
#include <d3d11.h>
#include <dxgi1_2.h>
#include <wrl/client.h>
#include <atomic>
#include <cstdint>
#include <iterator>
#include <string_view>
#include <vector>

namespace {

struct DirectSession {
    WinAndSurfaceV1 surface{};
    WinAndTaskSurfaceV3 task_surface{};
    bool has_task_surface = false;
    unsigned presented = 0;
    bool software = false;
    std::vector<std::uint32_t> pixels;
#ifdef WINAND_TEST_ANGLE
    std::unique_ptr<winand::runtime::AngleEglBridge> bridge;
    std::unique_ptr<winand::elf::Image> image;
#endif
};
DirectSession direct;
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
    HWND window = nullptr;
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
    if (std::wstring_view(guest->packages[0].name) == L"direct-test.apk") {
        // Engine startup must not reveal the native host before a frame.
        bool visible = false;
        ::EnumWindows([](HWND window, LPARAM result) -> BOOL {
            DWORD process = 0;
            wchar_t name[64]{};
            ::GetWindowThreadProcessId(window, &process);
            if (process != ::GetCurrentProcessId() || !::IsWindowVisible(window) ||
                !::GetClassNameW(window, name, static_cast<int>(std::size(name))) ||
                std::wstring_view(name) != L"WinAnd.NativeHost.V1")
                return TRUE;
            *reinterpret_cast<bool*>(result) = true;
            return FALSE;
        }, reinterpret_cast<LPARAM>(&visible));
        if (visible) return ERROR_INVALID_WINDOW_HANDLE;
        direct = {};
        direct.software = guest->argc == 1 && std::wstring_view(guest->argv[0]) == L"--software";
#ifdef WINAND_TEST_ANGLE
        if (guest->argc == 2) {
            try {
                std::ifstream input(std::filesystem::path(guest->argv[0]), std::ios::binary);
                if (!input) return 98;
                const std::vector<char> bytes{std::istreambuf_iterator<char>(input), {}};
                direct.bridge = std::make_unique<winand::runtime::AngleEglBridge>(guest->argv[1]);
                direct.image = std::make_unique<winand::elf::Image>(bytes,
                    winand::runtime::test::CreateVerifiedEmptyAdmission(bytes),
                    [](std::string_view symbol) {
                    return winand::runtime::ResolveArtGuestSymbol(symbol, {}, symbol == "memcpy",
                        GetModuleHandleW(L"libbionic-win.dll"), direct.bridge.get());
                });
            } catch (...) {
                direct = {};
                return 99;
            }
        }
#endif
        *session = &direct;
        return 0;
    }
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
                {static_cast<const char*>(package.data), static_cast<size_t>(package.size)},
                winand::runtime::test::CreateVerifiedEmptyAdmission(
                    {static_cast<const char*>(package.data), static_cast<size_t>(package.size)}),
                ResolveBionic),
                nullptr, preview, 0, 0, {}, 0};
            return 0;
        } catch (...) {
            return 94;
        }
    }
#endif
    return std::wstring_view(package.name) == L"base.apk" && package.size == 4 &&
        std::string_view(static_cast<const char*>(package.data), 4) == "base" ? 42 : 92;
}

void WINAPI TaskSurface(void* session, const WinAndTaskSurfaceV3* surface) {
    if (session != &direct) return;
    direct.has_task_surface = surface && surface->d3d11_texture;
    direct.task_surface = surface ? *surface : WinAndTaskSurfaceV3{};
}

int WINAPI TaskFrame(void* session, WinAndTaskFrameV3* frame) {
    if (!frame) return 87;
    *frame = {};
    if (session != &direct || !direct.has_task_surface) return 87;
    *frame = {WinAndTaskFrameFormatV3::SharedD3d11Texture,
              direct.task_surface.task_id,
              direct.task_surface.generation,
              direct.task_surface.width,
              direct.task_surface.height,
              winand_dxgi_format_bgra8,
              static_cast<std::uint64_t>(++direct.presented)};
    return 0;
}

void WINAPI Surface(void* session, const WinAndSurfaceV1* surface) {
    if (session == &direct) {
        direct.surface = surface ? *surface : WinAndSurfaceV1{};
        if (!surface) direct.has_task_surface = false;
        return;
    }
    if (session == &wake_test_session) return;
#ifdef WINAND_TEST_ELF_ENGINE
    auto& guest = *static_cast<NativeGuest*>(session);
    guest.window = surface && surface->dxgi_swap_chain ? surface->window : nullptr;
    guest.width = guest.window ? surface->width : 0;
    guest.height = guest.window ? surface->height : 0;
#endif
}
void WINAPI Activity(void*, WinAndActivityV1) {}
void WINAPI Input(void*, const WinAndInputV1*) {}
int WINAPI Frame(void* session, WinAndFrameV1* frame) {
    if (frame) *frame = {};
    if (session == &direct) {
        const auto& surface = direct.surface;
        auto* chain = static_cast<IDXGISwapChain1*>(surface.dxgi_swap_chain);
        auto* device = static_cast<ID3D11Device*>(surface.d3d11_device);
        UINT presents = 0;
        if (!chain || !device || FAILED(chain->GetLastPresentCount(&presents)) ||
            presents != direct.presented) return 96;
        RECT client{};
        if ((::IsWindowVisible(surface.window) != FALSE) != (presents != 0) ||
            !::GetClientRect(surface.window, &client) || client.right <= 0 || client.bottom <= 0)
            return ERROR_INVALID_WINDOW_HANDLE;
        if (presents == 3) return 43;
        if (direct.software) {
            direct.pixels.assign(static_cast<size_t>(surface.width) * surface.height, 0xff386bd1U);
            ++direct.presented;
            *frame = {direct.pixels.data(), direct.pixels.size() * sizeof(std::uint32_t),
                surface.width, surface.height, surface.width * 4U,
                WinAndPixelFormatV1::Bgra8};
            return 0;
        }
        Microsoft::WRL::ComPtr<ID3D11Texture2D> buffer;
        if (FAILED(chain->GetBuffer(0, IID_PPV_ARGS(&buffer)))) return 97;
#ifdef WINAND_TEST_ANGLE
        if (direct.bridge) {
            std::wstring error;
            if (!direct.bridge->Initialize(device, error)) return 100;
            using Draw = int (__attribute__((sysv_abi)) *)(void*, void*, int);
            const auto draw = reinterpret_cast<Draw>(
                direct.image->FindFunction("guest_angle_render_host_texture"));
            if (!draw || draw(device, buffer.Get(), surface.width) != 0) return 101;
        } else
#endif
        {
            Microsoft::WRL::ComPtr<ID3D11RenderTargetView> view;
            Microsoft::WRL::ComPtr<ID3D11DeviceContext> context;
            if (FAILED(device->CreateRenderTargetView(buffer.Get(), nullptr, &view))) return 97;
            device->GetImmediateContext(&context);
            const float color[]{0.1f, 0.2f, 0.3f * (direct.presented + 1), 1.0f};
            context->ClearRenderTargetView(view.Get(), color);
        }
        ++direct.presented;
        *frame = {nullptr, 0, surface.width, surface.height, 0,
                  WinAndPixelFormatV1::CompositionBackBuffer};
        return 0;
    }
#ifdef WINAND_TEST_ELF_ENGINE
    auto& guest = *static_cast<NativeGuest*>(session);
    using Answer = int (__attribute__((sysv_abi)) *)(int, int);
    const auto answer = reinterpret_cast<Answer>(guest.image.FindFunction("fixture_answer"));
    if (!guest.window || !answer) return 95;
    if (!guest.preview && ((::IsWindowVisible(guest.window) != FALSE) != (guest.frames != 0)))
        return ERROR_INVALID_WINDOW_HANDLE;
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
    if (session == &direct) {
#ifdef WINAND_TEST_ANGLE
        direct.image.reset();
        direct.bridge.reset();
#endif
        return;
    }
    if (session == &wake_test_session) return;
#ifdef WINAND_TEST_ELF_ENGINE
    delete static_cast<NativeGuest*>(session);
#endif
}

void WINAPI Wake(void*) { wake_count.fetch_add(1, std::memory_order_relaxed); }

const WinAndAndroidEngineV1 engine{sizeof(engine), Start, Surface, Activity, Input, Frame, Stop};
const WinAndAndroidEngineV2 engine_v2{sizeof(engine_v2), &engine, Wake};
const WinAndAndroidEngineV3 engine_v3{sizeof(engine_v3), &engine_v2, TaskSurface, TaskFrame};

} // namespace

extern "C" __declspec(dllexport) const WinAndAndroidEngineV1* WINAPI WinAndGetAndroidEngineV1() {
    return &engine;
}

extern "C" __declspec(dllexport) const WinAndAndroidEngineV2* WINAPI WinAndGetAndroidEngineV2() {
    return &engine_v2;
}

extern "C" __declspec(dllexport) const WinAndAndroidEngineV3* WINAPI WinAndGetAndroidEngineV3() {
    return &engine_v3;
}

extern "C" __declspec(dllexport) LONG WINAPI WinAndTestGetWakeCountV1() {
    return wake_count.load(std::memory_order_relaxed);
}
