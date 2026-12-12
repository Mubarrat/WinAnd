#include "angle_egl_bridge.h"

#include "libc/tls.h"

#include <atomic>
#include <cstdio>
#include <tuple>
#ifdef WINAND_ANGLE_HWUI
#include <d3d11.h>
#include <dxgi1_2.h>
#include <wrl/client.h>
#include <GLES3/gl32.h>
#define GL_GLEXT_PROTOTYPES 1
#include <GLES2/gl2ext.h>
#include <GLES2/gl2ext_angle.h>
#include <type_traits>
#endif
#include <cstring>
#include <exception>
#include <utility>

namespace winand::runtime {
namespace {

constexpr unsigned int egl_platform_angle = 0x3202;
constexpr unsigned int egl_platform_device_ext = 0x313f;
constexpr unsigned int egl_d3d11_device_angle = 0x33a1;
constexpr int egl_platform_angle_type = 0x3203;
constexpr int egl_platform_angle_type_d3d11 = 0x3208;
constexpr int egl_none = 0x3038;
constexpr int egl_extensions = 0x3055;
constexpr int egl_success = 0x3000;
constexpr int egl_bad_display = 0x3008;
constexpr int egl_not_initialized = 0x3001;
constexpr int egl_bad_attribute = 0x3004;

#define WINAND_GUEST_EGL_ABI __attribute__((sysv_abi))

std::atomic<AngleEglBridge*> active_bridge{};

bool HasExtension(const char* extensions, std::string_view wanted) noexcept {
    if (!extensions || wanted.empty()) return false;
    const std::string_view list(extensions);
    std::size_t offset = 0;
    while (offset < list.size()) {
        while (offset < list.size() && list[offset] == ' ') ++offset;
        const auto end = list.find(' ', offset);
        const auto token = list.substr(offset, end == std::string_view::npos
            ? list.size() - offset : end - offset);
        if (token == wanted) return true;
        if (end == std::string_view::npos) break;
        offset = end + 1;
    }
    return false;
}

std::wstring ErrorMessage(const wchar_t* operation, DWORD error) {
    return std::wstring(operation) + L" (Windows error " + std::to_wstring(error) + L").";
}

bool HwuiEglDiagnosticsEnabled() noexcept {
    wchar_t value[2]{};
    return ::GetEnvironmentVariableW(L"WINAND_HWUI_EGL_DIAGNOSTICS", value,
        static_cast<DWORD>(std::size(value))) == 1 && value[0] == L'1';
}

} // namespace

AngleEglBridge::AngleEglBridge(std::filesystem::path runtime_directory)
    : runtime_directory_(std::move(runtime_directory)) {}

AngleEglBridge::~AngleEglBridge() {
    auto* expected = this;
    active_bridge.compare_exchange_strong(expected, nullptr, std::memory_order_acq_rel);
    BindComposition(nullptr);
    if (egl_module_ && display_) {
        using TerminateFn = unsigned int (WINAPI*)(void*);
        const auto terminate = reinterpret_cast<TerminateFn>(
            GetProcAddress(egl_module_, "eglTerminate"));
        if (terminate) terminate(display_);
    }
    if (egl_device_ && release_device_) release_device_(egl_device_);
    if (gles_module_) FreeLibrary(gles_module_);
    if (egl_module_) FreeLibrary(egl_module_);
}

bool AngleEglBridge::WaitForSwap(std::uint64_t previous, std::chrono::milliseconds timeout) {
    if (swaps() != previous) return true;
    std::unique_lock lock(swap_mutex_);
    return swap_ready_.wait_for(lock, timeout, [&] { return swaps() != previous; });
}

void AngleEglBridge::BindComposition(IDXGISwapChain1* chain) noexcept {
    if (chain_ == chain) return;

    // The EGL pbuffer is backed by swap-chain buffer zero. Destroy the EGL
    // surface before the host calls ResizeBuffers, or DXGI will keep the old
    // buffer alive and reject the resize.
    auto* old_surface = window_surface_.exchange(nullptr, std::memory_order_acq_rel);
    if (old_surface && display_ && destroy_surface_) {
        const winand::GuestFsScope fs;
        if (fs.active() && !destroy_surface_(display_, old_surface)) {
#ifdef WINAND_ANGLE_HWUI
            if (HwuiEglDiagnosticsEnabled()) {
                std::fprintf(stderr,
                    "[WinAnd ANGLE EGL] eglDestroySurface during composition detach failed: 0x%x\n",
                    get_error_ ? static_cast<unsigned>(get_error_()) : 0u);
                std::fflush(stderr);
            }
#endif
        }
    }
    chain_ = chain;
}

bool AngleEglBridge::Initialize(std::wstring& error) noexcept {
    return Initialize(nullptr, error);
}

bool AngleEglBridge::Initialize(ID3D11Device* host_device, std::wstring& error) noexcept {
    try {
        const std::lock_guard lock(mutex_);
        return InitializeLocked(host_device, error);
    } catch (const std::exception& failure) {
        error = L"ANGLE EGL initialization failed: ";
        for (const auto ch : std::string_view(failure.what()))
            error.push_back(static_cast<unsigned char>(ch));
        return false;
    } catch (...) {
        error = L"ANGLE EGL initialization failed with an unknown error.";
        return false;
    }
}

bool AngleEglBridge::InitializeLocked(ID3D11Device* host_device, std::wstring& error) {
    if (display_ && major_ > 0) {
        if (host_device_ != host_device) {
            error = L"ANGLE EGL was already initialized with a different D3D11 device.";
            return false;
        }
        return true;
    }
    if (auto* current = active_bridge.load(std::memory_order_acquire); current && current != this) {
        error = L"Only one active ANGLE guest EGL bridge is supported per process.";
        return false;
    }
    if (runtime_directory_.empty()) {
        error = L"The ANGLE runtime directory is empty.";
        return false;
    }
    const auto load = [&](const wchar_t* name, HMODULE& module) {
        const auto path = runtime_directory_ / name;
        module = LoadLibraryExW(path.c_str(), nullptr,
            LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
        if (!module) {
            error = ErrorMessage(L"Cannot load ANGLE runtime DLL", GetLastError()) +
                L" Path: " + path.wstring();
            return false;
        }
        return true;
    };
    if (!egl_module_ && !load(L"libEGL.dll", egl_module_)) return false;
    if (!gles_module_ && !load(L"libGLESv2.dll", gles_module_)) return false;

    const auto export_function = [&](const char* name) -> FARPROC {
        return GetProcAddress(egl_module_, name);
    };
    initialize_ = reinterpret_cast<InitializeFn>(export_function("eglInitialize"));
    get_error_ = reinterpret_cast<GetErrorFn>(export_function("eglGetError"));
    query_string_ = reinterpret_cast<QueryStringFn>(export_function("eglQueryString"));
    get_proc_address_ = reinterpret_cast<GetProcAddressFn>(export_function("eglGetProcAddress"));
    choose_config_ = reinterpret_cast<ChooseConfigFn>(export_function("eglChooseConfig"));
    bind_api_ = reinterpret_cast<BindApiFn>(export_function("eglBindAPI"));
    make_current_ = reinterpret_cast<MakeCurrentFn>(export_function("eglMakeCurrent"));
    create_pbuffer_surface_ = reinterpret_cast<CreateSurfaceFn>(
        export_function("eglCreatePbufferSurface"));
    create_context_ = reinterpret_cast<CreateContextFn>(export_function("eglCreateContext"));
    swap_buffers_ = reinterpret_cast<SwapBuffersFn>(export_function("eglSwapBuffers"));
    if (!initialize_ || !get_error_ || !query_string_ || !get_proc_address_ || !choose_config_ ||
        !bind_api_ || !make_current_ || !create_pbuffer_surface_ || !create_context_ || !swap_buffers_) {
        error = L"ANGLE libEGL.dll is missing a required EGL entry point.";
        return false;
    }
    get_platform_display_ = reinterpret_cast<GetPlatformDisplayFn>(
        get_proc_address_("eglGetPlatformDisplayEXT"));
    if (!get_platform_display_) {
        error = L"ANGLE does not expose eglGetPlatformDisplayEXT.";
        return false;
    }
    const auto client_extensions = query_string_(nullptr, egl_extensions);
    if (!HasExtension(client_extensions, "EGL_EXT_device_query")) {
        error = L"ANGLE does not expose EGL_EXT_device_query as a client extension.";
        return false;
    }
    if (host_device) {
        if (!HasExtension(client_extensions, "EGL_EXT_platform_device") ||
            !HasExtension(client_extensions, "EGL_ANGLE_device_creation_d3d11")) {
            error = L"ANGLE cannot create an EGL display from the host D3D11 device.";
            return false;
        }
        create_device_ = reinterpret_cast<CreateDeviceFn>(
            get_proc_address_("eglCreateDeviceANGLE"));
        release_device_ = reinterpret_cast<ReleaseDeviceFn>(
            get_proc_address_("eglReleaseDeviceANGLE"));
        if (!create_device_ || !release_device_) {
            error = L"ANGLE does not expose the D3D11 EGL device lifecycle functions.";
            return false;
        }
        egl_device_ = create_device_(egl_d3d11_device_angle, host_device, nullptr);
        if (!egl_device_) {
            error = L"ANGLE could not create an EGL device from the host D3D11 device.";
            return false;
        }
        display_ = get_platform_display_(egl_platform_device_ext, egl_device_, nullptr);
        if (!display_) {
            error = L"ANGLE could not create an EGL display for the host D3D11 device.";
            return false;
        }
        host_device_ = host_device;
    } else {
        const int display_attributes[] = {
            egl_platform_angle_type, egl_platform_angle_type_d3d11, egl_none};
        display_ = get_platform_display_(egl_platform_angle, nullptr, display_attributes);
    }
    query_surface_pointer_ = reinterpret_cast<QuerySurfacePointerFn>(
        get_proc_address_("eglQuerySurfacePointerANGLE"));
    query_context_ = reinterpret_cast<QueryContextFn>(get_proc_address_("eglQueryContext"));
    get_current_display_ = reinterpret_cast<GetCurrentDisplayFn>(
        get_proc_address_("eglGetCurrentDisplay"));
    get_current_context_ = reinterpret_cast<GetCurrentContextFn>(
        get_proc_address_("eglGetCurrentContext"));
    get_config_attrib_ = reinterpret_cast<GetConfigAttribFn>(
        get_proc_address_("eglGetConfigAttrib"));
    destroy_context_ = reinterpret_cast<DestroyContextFn>(
        get_proc_address_("eglDestroyContext"));
    destroy_surface_ = reinterpret_cast<DestroySurfaceFn>(
        get_proc_address_("eglDestroySurface"));
    terminate_ = reinterpret_cast<TerminateFn>(get_proc_address_("eglTerminate"));
    release_thread_ = reinterpret_cast<ReleaseThreadFn>(get_proc_address_("eglReleaseThread"));
    swap_interval_ = reinterpret_cast<SwapIntervalFn>(get_proc_address_("eglSwapInterval"));
    query_surface_ = reinterpret_cast<QuerySurfaceFn>(get_proc_address_("eglQuerySurface"));
    surface_attrib_ = reinterpret_cast<SurfaceAttribFn>(get_proc_address_("eglSurfaceAttrib"));
    create_image_ = reinterpret_cast<CreateImageFn>(get_proc_address_("eglCreateImageKHR"));
    destroy_image_ = reinterpret_cast<DestroyImageFn>(get_proc_address_("eglDestroyImageKHR"));
    create_sync_ = reinterpret_cast<CreateSyncFn>(get_proc_address_("eglCreateSyncKHR"));
    destroy_sync_ = reinterpret_cast<DestroySyncFn>(get_proc_address_("eglDestroySyncKHR"));
    client_wait_sync_ = reinterpret_cast<ClientWaitSyncFn>(
        get_proc_address_("eglClientWaitSyncKHR"));
    wait_sync_ = reinterpret_cast<WaitSyncFn>(get_proc_address_("eglWaitSyncKHR"));
    set_damage_region_ = reinterpret_cast<SetDamageRegionFn>(
        get_proc_address_("eglSetDamageRegionKHR"));
    swap_buffers_with_damage_ = reinterpret_cast<SwapBuffersWithDamageFn>(
        get_proc_address_("eglSwapBuffersWithDamageKHR"));
    gl_clear_color_ = reinterpret_cast<GlClearColorFn>(
        GetProcAddress(gles_module_, "glClearColor"));
    gl_clear_ = reinterpret_cast<GlClearFn>(GetProcAddress(gles_module_, "glClear"));
    gl_finish_ = reinterpret_cast<GlFinishFn>(GetProcAddress(gles_module_, "glFinish"));
    gl_flush_ = reinterpret_cast<GlFlushFn>(GetProcAddress(gles_module_, "glFlush"));
    if (!query_surface_pointer_ || !query_context_ || !get_current_display_ ||
        !get_current_context_ || !get_config_attrib_ || !destroy_context_ ||
        !destroy_surface_ || !terminate_ || !release_thread_ || !swap_interval_ ||
        !query_surface_ || !surface_attrib_ || !create_image_ || !destroy_image_ ||
        !create_sync_ || !destroy_sync_ || !client_wait_sync_ || !wait_sync_ ||
        !set_damage_region_ || !swap_buffers_with_damage_ || !gl_clear_color_ || !gl_clear_ ||
        !gl_finish_ || !gl_flush_) {
        error = L"ANGLE is missing a required EGL core, D3D texture, or GLES entry point.";
        return false;
    }
    if (!display_) {
        error = L"ANGLE could not create its EGL display.";
        return false;
    }
    if (!initialize_(display_, &major_, &minor_)) {
        error = L"ANGLE eglInitialize failed for its D3D11 display.";
        display_ = nullptr;
        major_ = minor_ = 0;
        return false;
    }
    const auto extensions = query_string_(display_, egl_extensions);
    window_extensions_ = extensions ? extensions : "";
    if (!HasExtension(extensions, "EGL_KHR_swap_buffers_with_damage"))
        window_extensions_ += " EGL_KHR_swap_buffers_with_damage";
    supports_khr_image_base_ = HasExtension(extensions, "EGL_KHR_image_base");
    supports_khr_fence_sync_ = HasExtension(extensions, "EGL_KHR_fence_sync");
    supports_khr_wait_sync_ = HasExtension(extensions, "EGL_KHR_wait_sync");
    supports_khr_partial_update_ = HasExtension(extensions, "EGL_KHR_partial_update");
    supports_khr_swap_buffers_with_damage_ =
        HasExtension(extensions, "EGL_KHR_swap_buffers_with_damage");
    if (!HasExtension(extensions, "EGL_ANGLE_query_surface_pointer") ||
        !HasExtension(extensions, "EGL_ANGLE_surface_d3d_texture_2d_share_handle") ||
        !HasExtension(extensions, "EGL_ANGLE_d3d_texture_client_buffer")) {
        error = L"ANGLE D3D11 display lacks the required D3D texture or EGL device extensions.";
        return false;
    }
    create_pbuffer_from_client_buffer_ = reinterpret_cast<CreatePbufferFromClientBufferFn>(
        get_proc_address_("eglCreatePbufferFromClientBuffer"));
    query_display_attrib_ = reinterpret_cast<QueryDisplayAttribFn>(
        get_proc_address_("eglQueryDisplayAttribEXT"));
    query_device_attrib_ = reinterpret_cast<QueryDeviceAttribFn>(
        get_proc_address_("eglQueryDeviceAttribEXT"));
    if (!create_pbuffer_from_client_buffer_ || !query_display_attrib_ || !query_device_attrib_) {
        error = L"ANGLE does not expose its D3D texture EGL entry points.";
        return false;
    }
    auto* expected = static_cast<AngleEglBridge*>(nullptr);
    if (!active_bridge.compare_exchange_strong(expected, this, std::memory_order_acq_rel) &&
        expected != this) {
        error = L"Another ANGLE guest EGL bridge became active during initialization.";
        return false;
    }
    error.clear();
    return true;
}

#ifdef WINAND_ANGLE_HWUI
template<class Result, class... Args, class Name>
struct AngleEglBridge::GlCall<Result (WINAPI*)(Args...), Name> {
    static Result WINAND_GUEST_EGL_ABI Invoke(Args... args) noexcept {
        auto* bridge = Active();
        if (bridge && bridge->get_proc_address_) {
            using Proc = Result (WINAPI*)(Args...);
            auto proc = reinterpret_cast<Proc>(bridge->get_proc_address_(Name::name()));
            // EGL implementations may omit core GLES entry points from
            // eglGetProcAddress even though libGLESv2 exports them directly.
            if (!proc && bridge->gles_module_) {
                const auto exported = ::GetProcAddress(bridge->gles_module_, Name::name());
                proc = reinterpret_cast<Proc>(exported);
                if (!proc && HwuiEglDiagnosticsEnabled() &&
                    std::string_view(Name::name()) == "glGetIntegerv") {
                    std::fprintf(stderr,
                        "[WinAnd ANGLE EGL] direct export lookup %s module=%p proc=%p error=%lu\n",
                        Name::name(), bridge->gles_module_, reinterpret_cast<void*>(exported),
                        static_cast<unsigned long>(GetLastError()));
                    std::fflush(stderr);
                }
            }
            if (proc) {
                if (std::string_view(Name::name()) == "glReadPixels") ++bridge->readbacks_;
                if constexpr (std::is_void_v<Result>) {
                    proc(args...);
                    if (HwuiEglDiagnosticsEnabled() &&
                        std::string_view(Name::name()) == "glGetIntegerv") {
                        static std::atomic<unsigned> diagnostic_calls{};
                        if (diagnostic_calls.fetch_add(1, std::memory_order_relaxed) < 16) {
                            if constexpr (sizeof...(Args) == 2) {
                                const auto values = std::forward_as_tuple(args...);
                                using Output = std::remove_reference_t<decltype(std::get<1>(values))>;
                                if constexpr (std::is_pointer_v<Output> &&
                                    std::is_same_v<std::remove_cv_t<std::remove_pointer_t<Output>>, int>) {
                                    std::fprintf(stderr,
                                        "[WinAnd ANGLE EGL] glGetIntegerv(0x%x) -> %d\n",
                                        static_cast<unsigned>(std::get<0>(values)),
                                        *std::get<1>(values));
                                }
                            }
                            std::fflush(stderr);
                        }
                    }
                    return;
                } else {
                    auto result = proc(args...);
                    if (HwuiEglDiagnosticsEnabled() &&
                        (std::string_view(Name::name()) == "glGetString" ||
                         std::string_view(Name::name()) == "glGetStringi" ||
                         std::string_view(Name::name()) == "glGetIntegerv")) {
                        static std::atomic<unsigned> diagnostic_calls{};
                        if (diagnostic_calls.fetch_add(1, std::memory_order_relaxed) < 16) {
                            if constexpr (std::is_pointer_v<Result>) {
                                if (std::string_view(Name::name()) == "glGetStringi") {
                                    std::fprintf(stderr, "[WinAnd ANGLE EGL] glGetStringi -> %s\n",
                                        result ? reinterpret_cast<const char*>(result) : "<null>");
                                } else {
                                    std::fprintf(stderr, "[WinAnd ANGLE EGL] %s -> %s\n",
                                        Name::name(), result ? "nonnull" : "null");
                                }
                            } else {
                                std::fprintf(stderr, "[WinAnd ANGLE EGL] %s completed\n", Name::name());
                            }
                            std::fflush(stderr);
                        }
                    }
                    return result;
                }
            }
            if (HwuiEglDiagnosticsEnabled()) {
                static std::atomic<unsigned> missing_procs{};
                if (missing_procs.fetch_add(1, std::memory_order_relaxed) < 32) {
                    std::fprintf(stderr, "[WinAnd ANGLE EGL] missing ANGLE proc %s\n", Name::name());
                    std::fflush(stderr);
                }
            }
        }
        if constexpr (!std::is_void_v<Result>) return {};
    }
};

void* WINAND_GUEST_EGL_ABI AngleEglBridge::GuestWindowSurface(
    void* display, void* config, void* window, const int*) noexcept {
    auto* bridge = Active();
    if (!bridge || !bridge->chain_ || !window) return nullptr;
    // The renderer periodically recreates its Surface (see
    // ArtSoftwareRenderer): HWUI then asks for a fresh window surface.
    // Destroy the previous pbuffer first so the new one wraps the
    // current back buffer instead of being rejected.
    if (auto* old_surface = bridge->window_surface_.exchange(
            nullptr, std::memory_order_acq_rel)) {
        if (bridge->display_ && bridge->destroy_surface_)
            bridge->destroy_surface_(bridge->display_, old_surface);
    }
    Microsoft::WRL::ComPtr<ID3D11Texture2D> buffer;
    if (FAILED(bridge->chain_->GetBuffer(0, IID_PPV_ARGS(&buffer)))) return nullptr;
    const int attrs[]{egl_none};
    auto* surface = bridge->GuestCreatePbufferFromClientBuffer(
        display, 0x33a3, buffer.Get(), config, attrs);
    bridge->window_surface_ = surface;
    if (HwuiEglDiagnosticsEnabled()) {
        std::fprintf(stderr, "[WinAnd ANGLE EGL] host client-buffer surface=%p texture=%p\n",
            surface, buffer.Get());
        std::fflush(stderr);
    }
    return surface;
}

// ANGLE's client-buffer surface needs no Android frame timestamp hint.
void WINAND_GUEST_EGL_ABI AngleEglBridge::BeginFrame(void*, void*) noexcept {}
int WINAND_GUEST_EGL_ABI AngleEglBridge::DupFence(void*, void*) noexcept { return -1; }
void* WINAND_GUEST_EGL_ABI AngleEglBridge::NativeBuffer(void*) noexcept { return nullptr; }
#endif

void* AngleEglBridge::ResolveGuestSymbol(std::string_view symbol) noexcept {
#ifdef WINAND_ANGLE_HWUI
    if (symbol == "eglCreateWindowSurface") return reinterpret_cast<void*>(&GuestWindowSurface);
    if (symbol == "_Z13eglBeginFramePvS_") return reinterpret_cast<void*>(&BeginFrame);
    if (symbol == "eglDupNativeFenceFDANDROID") return reinterpret_cast<void*>(&DupFence);
    if (symbol == "eglGetNativeClientBufferANDROID") return reinterpret_cast<void*>(&NativeBuffer);
    if (symbol.starts_with("gl")) {
#define WINAND_GL(fn) if (symbol == #fn) { \
        struct Symbol { static const char* name() { return #fn; } }; \
        return reinterpret_cast<void*>(&GlCall<decltype(&fn), Symbol>::Invoke); }
#include "gles_symbols.inc"
        WINAND_GL(glEGLImageTargetTexture2DOES)
#undef WINAND_GL
        if (HwuiEglDiagnosticsEnabled()) {
            static std::atomic<unsigned> unresolved_symbols{};
            if (unresolved_symbols.fetch_add(1, std::memory_order_relaxed) < 32) {
                std::fprintf(stderr, "[WinAnd ANGLE EGL] unresolved guest symbol %.*s\n",
                    static_cast<int>(symbol.size()), symbol.data());
                std::fflush(stderr);
            }
        }
    }
#endif
    if (symbol == "eglGetDisplay") return reinterpret_cast<void*>(&GuestGetDisplayEntry);
    if (symbol == "eglInitialize") return reinterpret_cast<void*>(&GuestInitializeEntry);
    if (symbol == "eglQueryString") return reinterpret_cast<void*>(&GuestQueryStringEntry);
    if (symbol == "eglGetError") return reinterpret_cast<void*>(&GuestGetErrorEntry);
    if (symbol == "eglGetProcAddress") return reinterpret_cast<void*>(&GuestGetProcAddressEntry);
    if (symbol == "eglChooseConfig") return reinterpret_cast<void*>(&GuestChooseConfigEntry);
    if (symbol == "eglBindAPI") return reinterpret_cast<void*>(&GuestBindApiEntry);
    if (symbol == "eglCreateContext") return reinterpret_cast<void*>(&GuestCreateContextEntry);
    if (symbol == "eglCreatePbufferSurface")
        return reinterpret_cast<void*>(&GuestCreatePbufferSurfaceEntry);
    if (symbol == "eglMakeCurrent") return reinterpret_cast<void*>(&GuestMakeCurrentEntry);
    if (symbol == "eglSwapBuffers") return reinterpret_cast<void*>(&GuestSwapBuffersEntry);
    if (symbol == "eglQuerySurfacePointerANGLE")
        return reinterpret_cast<void*>(&GuestQuerySurfacePointerEntry);
    if (symbol == "eglQueryContext") return reinterpret_cast<void*>(&GuestQueryContextEntry);
    if (symbol == "eglGetCurrentDisplay")
        return reinterpret_cast<void*>(&GuestGetCurrentDisplayEntry);
    if (symbol == "eglGetCurrentContext")
        return reinterpret_cast<void*>(&GuestGetCurrentContextEntry);
    if (symbol == "eglGetConfigAttrib")
        return reinterpret_cast<void*>(&GuestGetConfigAttribEntry);
    if (symbol == "eglDestroyContext")
        return reinterpret_cast<void*>(&GuestDestroyContextEntry);
    if (symbol == "eglDestroySurface")
        return reinterpret_cast<void*>(&GuestDestroySurfaceEntry);
    if (symbol == "eglTerminate") return reinterpret_cast<void*>(&GuestTerminateEntry);
    if (symbol == "eglReleaseThread") return reinterpret_cast<void*>(&GuestReleaseThreadEntry);
    if (symbol == "eglSwapInterval") return reinterpret_cast<void*>(&GuestSwapIntervalEntry);
    if (symbol == "eglQuerySurface") return reinterpret_cast<void*>(&GuestQuerySurfaceEntry);
    if (symbol == "eglSurfaceAttrib") return reinterpret_cast<void*>(&GuestSurfaceAttribEntry);
    if (symbol == "eglCreateImageKHR") return reinterpret_cast<void*>(&GuestCreateImageEntry);
    if (symbol == "eglDestroyImageKHR") return reinterpret_cast<void*>(&GuestDestroyImageEntry);
    if (symbol == "eglCreateSyncKHR") return reinterpret_cast<void*>(&GuestCreateSyncEntry);
    if (symbol == "eglDestroySyncKHR") return reinterpret_cast<void*>(&GuestDestroySyncEntry);
    if (symbol == "eglClientWaitSyncKHR")
        return reinterpret_cast<void*>(&GuestClientWaitSyncEntry);
    if (symbol == "eglWaitSyncKHR") return reinterpret_cast<void*>(&GuestWaitSyncEntry);
    if (symbol == "eglSetDamageRegionKHR")
        return reinterpret_cast<void*>(&GuestSetDamageRegionEntry);
    if (symbol == "eglSwapBuffersWithDamageKHR")
        return reinterpret_cast<void*>(&GuestSwapBuffersWithDamageEntry);
    if (symbol == "eglCreatePbufferFromClientBuffer")
        return reinterpret_cast<void*>(&GuestCreatePbufferFromClientBufferEntry);
    if (symbol == "eglQueryDisplayAttribEXT")
        return reinterpret_cast<void*>(&GuestQueryDisplayAttribEntry);
    if (symbol == "eglQueryDeviceAttribEXT")
        return reinterpret_cast<void*>(&GuestQueryDeviceAttribEntry);
    if (symbol == "glClearColor") return reinterpret_cast<void*>(&GuestGlClearColorEntry);
    if (symbol == "glClear") return reinterpret_cast<void*>(&GuestGlClearEntry);
    if (symbol == "glFinish") return reinterpret_cast<void*>(&GuestGlFinishEntry);
    if (symbol == "glFlush") return reinterpret_cast<void*>(&GuestGlFlushEntry);
    return nullptr;
}

void* AngleEglBridge::GuestGetDisplay(void* native_display) noexcept {
    if (native_display) {
        last_error_.store(egl_bad_display, std::memory_order_relaxed);
        return nullptr;
    }
    return display_;
}

void* AngleEglBridge::GuestGetProcAddress(const char* name) noexcept {
    if (!name) return nullptr;
    const std::string_view symbol(name);
    if ((symbol == "eglCreateImageKHR" || symbol == "eglDestroyImageKHR") &&
        !supports_khr_image_base_) return nullptr;
    if ((symbol == "eglCreateSyncKHR" || symbol == "eglDestroySyncKHR" ||
         symbol == "eglClientWaitSyncKHR") && !supports_khr_fence_sync_) return nullptr;
    if (symbol == "eglWaitSyncKHR" && !supports_khr_wait_sync_) return nullptr;
    if (symbol == "eglSetDamageRegionKHR" && !supports_khr_partial_update_) return nullptr;
    if (symbol == "eglSwapBuffersWithDamageKHR" &&
        !supports_khr_swap_buffers_with_damage_) return nullptr;
    return ResolveGuestSymbol(symbol);
}

unsigned int AngleEglBridge::GuestInitialize(void* display, int* major, int* minor) noexcept {
    const winand::GuestFsScope fs;
    if (!fs.active() || display != display_ || !initialize_) {
        last_error_.store(egl_bad_display, std::memory_order_relaxed);
        return 0;
    }
    const auto success = initialize_(display_, major, minor);
    last_error_.store(success ? egl_success : egl_not_initialized, std::memory_order_relaxed);
    return success;
}

const char* AngleEglBridge::GuestQueryString(void* display, int name) noexcept {
    const winand::GuestFsScope fs;
    if (!fs.active() || display != display_ || !query_string_) {
        last_error_.store(egl_bad_display, std::memory_order_relaxed);
        return nullptr;
    }
    const auto* value = chain_ && name == egl_extensions ? window_extensions_.c_str()
                                                         : query_string_(display_, name);
    last_error_.store(value ? egl_success : egl_bad_attribute, std::memory_order_relaxed);
    return value;
}

unsigned int AngleEglBridge::GuestChooseConfig(void* display, const int* attributes,
                                               void** configs, int size, int* count) noexcept {
    const winand::GuestFsScope fs;
    if (!fs.active() || display != display_ || !choose_config_) {
        last_error_.store(egl_bad_display, std::memory_order_relaxed);
        return 0;
    }
    int local[65]{};
    if (chain_ && attributes) {
        for (int i = 0; i < 64; i += 2) {
            local[i] = attributes[i];
            if (local[i] == egl_none) { attributes = local; break; }
            local[i + 1] = attributes[i + 1];
            if (local[i] == 0x3033) local[i + 1] = 1; // EGL_PBUFFER_BIT
        }
    }
    const auto success = choose_config_(display_, attributes, configs, size, count);
    last_error_.store(success ? egl_success : get_error_(), std::memory_order_relaxed);
    return success;
}

unsigned int AngleEglBridge::GuestBindApi(unsigned int api) noexcept {
    const winand::GuestFsScope fs;
    if (!fs.active() || !bind_api_) {
        last_error_.store(egl_bad_attribute, std::memory_order_relaxed);
        return 0;
    }
    const auto success = bind_api_(api);
    last_error_.store(success ? egl_success : get_error_(), std::memory_order_relaxed);
    return success;
}

void* AngleEglBridge::GuestCreateContext(void* display, void* config, void* share,
                                          const int* attributes) noexcept {
    const winand::GuestFsScope fs;
    if (!fs.active() || display != display_ || !create_context_) {
        last_error_.store(egl_bad_display, std::memory_order_relaxed);
        return nullptr;
    }
    // Android consumes its telemetry hint in the EGL loader, before the driver.
    int filtered[65]{};
    if (chain_ && attributes) {
        int out = 0;
        for (int i = 0; i < 64; i += 2) {
            if (attributes[i] == egl_none) {
                filtered[out] = egl_none;
                attributes = filtered;
                break;
            }
            if (attributes[i] == 0x3570) continue; // EGL_TELEMETRY_HINT_ANDROID
            filtered[out++] = attributes[i];
            filtered[out++] = attributes[i + 1];
        }
    }
    auto* context = create_context_(display_, config, share, attributes);
    last_error_.store(context ? egl_success : get_error_(), std::memory_order_relaxed);
#ifdef WINAND_ANGLE_HWUI
    if (HwuiEglDiagnosticsEnabled()) {
        std::fprintf(stderr, "[WinAnd ANGLE EGL] createContext=%p config=%p share=%p error=0x%x\n",
            context, config, share, last_error_.load(std::memory_order_relaxed));
        std::fflush(stderr);
    }
#endif
    return context;
}

void* AngleEglBridge::GuestCreatePbufferSurface(void* display, void* config,
                                                const int* attributes) noexcept {
    const winand::GuestFsScope fs;
    if (!fs.active() || display != display_ || !create_pbuffer_surface_) {
        last_error_.store(egl_bad_display, std::memory_order_relaxed);
        return nullptr;
    }
    auto* surface = create_pbuffer_surface_(display_, config, attributes);
    last_error_.store(surface ? egl_success : get_error_(), std::memory_order_relaxed);
    return surface;
}

unsigned int AngleEglBridge::GuestMakeCurrent(void* display, void* draw, void* read,
                                              void* context) noexcept {
    const winand::GuestFsScope fs;
    if (!fs.active() || display != display_ || !make_current_) {
        last_error_.store(egl_bad_display, std::memory_order_relaxed);
        return 0;
    }
    const auto success = make_current_(display_, draw, read, context);
    last_error_.store(success ? egl_success : get_error_(), std::memory_order_relaxed);
#ifdef WINAND_ANGLE_HWUI
    if (HwuiEglDiagnosticsEnabled()) {
        using GlGetString = const unsigned char* (WINAPI*)(unsigned int);
        const auto get_string = reinterpret_cast<GlGetString>(get_proc_address_("glGetString"));
        const auto* version = success && get_string ? get_string(0x1f02) : nullptr;
        const auto* vendor = success && get_string ? get_string(0x1f00) : nullptr;
        std::fprintf(stderr,
            "[WinAnd ANGLE EGL] makeCurrent=%u draw=%p read=%p context=%p GLES=%p error=0x%x GL_VERSION=%s GL_VENDOR=%s\n",
            success, draw, read, context, gles_module_, last_error_.load(std::memory_order_relaxed),
            version ? reinterpret_cast<const char*>(version) : "<null>",
            vendor ? reinterpret_cast<const char*>(vendor) : "<null>");
        std::fflush(stderr);
    }
#endif
    return success;
}

unsigned int AngleEglBridge::GuestSwapBuffers(void* display, void* surface) noexcept {
    const winand::GuestFsScope fs;
    if (!fs.active() || display != display_ || !swap_buffers_) {
        last_error_.store(egl_bad_display, std::memory_order_relaxed);
        return 0;
    }
    if (HwuiEglDiagnosticsEnabled()) {
        static std::atomic<unsigned> diagnostic_swaps{};
        if (diagnostic_swaps.fetch_add(1, std::memory_order_relaxed) < 24) {
            std::fprintf(stderr,
                "[WinAnd ANGLE EGL] eglSwapBuffers surface=%p hostSurface=%p chain=%p\n",
                surface, window_surface_.load(std::memory_order_acquire), chain_);
            std::fflush(stderr);
        }
    }
    if (surface && surface == window_surface_.load(std::memory_order_acquire) && chain_) {
        // The EGL surface is a pbuffer view over the host swap-chain texture.
        // EGL cannot present that texture; the Win32 owner presents it after
        // this frame-completion signal returns.
        gl_flush_();
        {
            std::lock_guard lock(swap_mutex_);
            swaps_.fetch_add(1, std::memory_order_release);
        }
        swap_ready_.notify_one();
        last_error_.store(egl_success, std::memory_order_relaxed);
        if (HwuiEglDiagnosticsEnabled()) {
            std::fprintf(stderr, "[WinAnd ANGLE EGL] direct host frame swap #%llu\n",
                static_cast<unsigned long long>(swaps_.load(std::memory_order_relaxed)));
            std::fflush(stderr);
        }
        return 1;
    }
    const auto success = swap_buffers_(display_, surface);
    last_error_.store(success ? egl_success : get_error_(), std::memory_order_relaxed);
    return success;
}

unsigned int AngleEglBridge::GuestQuerySurfacePointer(void* display, void* surface,
                                                       int attribute, void** value) noexcept {
    const winand::GuestFsScope fs;
    if (!fs.active() || display != display_ || !query_surface_pointer_) {
        last_error_.store(egl_bad_display, std::memory_order_relaxed);
        return 0;
    }
    const auto success = query_surface_pointer_(display_, surface, attribute, value);
    last_error_.store(success ? egl_success : get_error_(), std::memory_order_relaxed);
    return success;
}

unsigned int AngleEglBridge::GuestQueryContext(void* display, void* context,
                                               int attribute, int* value) noexcept {
    const winand::GuestFsScope fs;
    if (!fs.active() || display != display_ || !query_context_) {
        last_error_.store(egl_bad_display, std::memory_order_relaxed);
        return 0;
    }
    const auto success = query_context_(display_, context, attribute, value);
    last_error_.store(success ? egl_success : get_error_(), std::memory_order_relaxed);
    return success;
}

void* AngleEglBridge::GuestGetCurrentDisplay() noexcept {
    const winand::GuestFsScope fs;
    if (!fs.active() || !get_current_display_) return nullptr;
    return get_current_display_();
}

void* AngleEglBridge::GuestGetCurrentContext() noexcept {
    const winand::GuestFsScope fs;
    if (!fs.active() || !get_current_context_) return nullptr;
    return get_current_context_();
}

unsigned int AngleEglBridge::GuestGetConfigAttrib(void* display, void* config,
                                                  int attribute, int* value) noexcept {
    const winand::GuestFsScope fs;
    if (!fs.active() || display != display_ || !get_config_attrib_) {
        last_error_.store(egl_bad_display, std::memory_order_relaxed);
        return 0;
    }
    const auto success = get_config_attrib_(display_, config, attribute, value);
    last_error_.store(success ? egl_success : get_error_(), std::memory_order_relaxed);
    return success;
}

unsigned int AngleEglBridge::GuestDestroyContext(void* display, void* context) noexcept {
    const winand::GuestFsScope fs;
    if (!fs.active() || display != display_ || !destroy_context_) {
        last_error_.store(egl_bad_display, std::memory_order_relaxed);
        return 0;
    }
    const auto success = destroy_context_(display_, context);
    last_error_.store(success ? egl_success : get_error_(), std::memory_order_relaxed);
    return success;
}

unsigned int AngleEglBridge::GuestDestroySurface(void* display, void* surface) noexcept {
    const winand::GuestFsScope fs;
    if (!fs.active() || display != display_ || !destroy_surface_) {
        last_error_.store(egl_bad_display, std::memory_order_relaxed);
        return 0;
    }
    const auto success = destroy_surface_(display_, surface);
    if (success && window_surface_ == surface) window_surface_ = nullptr;
    last_error_.store(success ? egl_success : get_error_(), std::memory_order_relaxed);
    return success;
}

unsigned int AngleEglBridge::GuestTerminate(void* display) noexcept {
    const winand::GuestFsScope fs;
    if (!fs.active() || display != display_ || !terminate_) {
        last_error_.store(egl_bad_display, std::memory_order_relaxed);
        return 0;
    }
    const auto success = terminate_(display_);
    last_error_.store(success ? egl_success : get_error_(), std::memory_order_relaxed);
    return success;
}

unsigned int AngleEglBridge::GuestReleaseThread() noexcept {
    const winand::GuestFsScope fs;
    if (!fs.active() || !release_thread_) {
        last_error_.store(egl_not_initialized, std::memory_order_relaxed);
        return 0;
    }
    const auto success = release_thread_();
    last_error_.store(success ? egl_success : get_error_(), std::memory_order_relaxed);
    return success;
}

unsigned int AngleEglBridge::GuestSwapInterval(void* display, int interval) noexcept {
    const winand::GuestFsScope fs;
    if (!fs.active() || display != display_ || !swap_interval_) {
        last_error_.store(egl_bad_display, std::memory_order_relaxed);
        return 0;
    }
    const auto success = swap_interval_(display_, interval);
    last_error_.store(success ? egl_success : get_error_(), std::memory_order_relaxed);
    return success;
}

unsigned int AngleEglBridge::GuestQuerySurface(void* display, void* surface,
                                               int attribute, int* value) noexcept {
    const winand::GuestFsScope fs;
    if (!fs.active() || display != display_ || !query_surface_) {
        last_error_.store(egl_bad_display, std::memory_order_relaxed);
        return 0;
    }
    const auto success = query_surface_(display_, surface, attribute, value);
    last_error_.store(success ? egl_success : get_error_(), std::memory_order_relaxed);
    return success;
}

unsigned int AngleEglBridge::GuestSurfaceAttrib(void* display, void* surface,
                                                int attribute, int value) noexcept {
    const winand::GuestFsScope fs;
    if (!fs.active() || display != display_ || !surface_attrib_) {
        last_error_.store(egl_bad_display, std::memory_order_relaxed);
        return 0;
    }
    const auto success = surface_attrib_(display_, surface, attribute, value);
    last_error_.store(success ? egl_success : get_error_(), std::memory_order_relaxed);
    return success;
}

void* AngleEglBridge::GuestCreateImage(void* display, void* context,
                                      unsigned int target, void* buffer,
                                      const int* attributes) noexcept {
    const winand::GuestFsScope fs;
    if (!fs.active() || display != display_ || !create_image_) {
        last_error_.store(egl_bad_display, std::memory_order_relaxed);
        return nullptr;
    }
    auto* image = create_image_(display_, context, target, buffer, attributes);
    last_error_.store(image ? egl_success : get_error_(), std::memory_order_relaxed);
    return image;
}

unsigned int AngleEglBridge::GuestDestroyImage(void* display, void* image) noexcept {
    const winand::GuestFsScope fs;
    if (!fs.active() || display != display_ || !destroy_image_) {
        last_error_.store(egl_bad_display, std::memory_order_relaxed);
        return 0;
    }
    const auto success = destroy_image_(display_, image);
    last_error_.store(success ? egl_success : get_error_(), std::memory_order_relaxed);
    return success;
}

void* AngleEglBridge::GuestCreateSync(void* display, unsigned int type,
                                      const int* attributes) noexcept {
    const winand::GuestFsScope fs;
    if (!fs.active() || display != display_ || !create_sync_) {
        last_error_.store(egl_bad_display, std::memory_order_relaxed);
        return nullptr;
    }
    auto* sync = create_sync_(display_, type, attributes);
    last_error_.store(sync ? egl_success : get_error_(), std::memory_order_relaxed);
    return sync;
}

unsigned int AngleEglBridge::GuestDestroySync(void* display, void* sync) noexcept {
    const winand::GuestFsScope fs;
    if (!fs.active() || display != display_ || !destroy_sync_) {
        last_error_.store(egl_bad_display, std::memory_order_relaxed);
        return 0;
    }
    const auto success = destroy_sync_(display_, sync);
    last_error_.store(success ? egl_success : get_error_(), std::memory_order_relaxed);
    return success;
}

unsigned int AngleEglBridge::GuestClientWaitSync(void* display, void* sync,
                                                 int flags, std::uint64_t timeout) noexcept {
    const winand::GuestFsScope fs;
    if (!fs.active() || display != display_ || !client_wait_sync_) {
        last_error_.store(egl_bad_display, std::memory_order_relaxed);
        return 0x30F7; // EGL_WAIT_FAILED_KHR
    }
    const auto result = client_wait_sync_(display_, sync, flags, timeout);
    last_error_.store(result == 0x30F7 ? get_error_() : egl_success,
                      std::memory_order_relaxed);
    return result;
}

unsigned int AngleEglBridge::GuestWaitSync(void* display, void* sync, int flags) noexcept {
    const winand::GuestFsScope fs;
    if (!fs.active() || display != display_ || !wait_sync_) {
        last_error_.store(egl_bad_display, std::memory_order_relaxed);
        return 0;
    }
    const auto success = wait_sync_(display_, sync, flags);
    last_error_.store(success ? egl_success : get_error_(), std::memory_order_relaxed);
    return success;
}

unsigned int AngleEglBridge::GuestSetDamageRegion(void* display, void* surface,
                                                  const int* rectangles, int count) noexcept {
    const winand::GuestFsScope fs;
    if (!fs.active() || display != display_ || !set_damage_region_) {
        last_error_.store(egl_bad_display, std::memory_order_relaxed);
        return 0;
    }
    const auto success = set_damage_region_(display_, surface, rectangles, count);
    last_error_.store(success ? egl_success : get_error_(), std::memory_order_relaxed);
    return success;
}

unsigned int AngleEglBridge::GuestSwapBuffersWithDamage(void* display, void* surface,
    const int* rectangles, int count) noexcept {
    const winand::GuestFsScope fs;
    if (fs.active() && display == display_ && surface && window_surface_ == surface) {
        // A full-frame swap is valid for every damage rectangle.
        return GuestSwapBuffers(display, surface);
    }
    if (!fs.active() || display != display_ || !swap_buffers_with_damage_) {
        last_error_.store(egl_bad_display, std::memory_order_relaxed);
        return 0;
    }
    const auto success = swap_buffers_with_damage_(display_, surface, rectangles, count);
    last_error_.store(success ? egl_success : get_error_(), std::memory_order_relaxed);
    return success;
}

void* AngleEglBridge::GuestCreatePbufferFromClientBuffer(
    void* display, unsigned int buffer_type, void* buffer, void* config,
    const int* attributes) noexcept {
    const winand::GuestFsScope fs;
    if (!fs.active() || display != display_ || !create_pbuffer_from_client_buffer_) {
        last_error_.store(egl_bad_display, std::memory_order_relaxed);
        return nullptr;
    }
    auto* surface = create_pbuffer_from_client_buffer_(display_, buffer_type, buffer,
                                                        config, attributes);
    last_error_.store(surface ? egl_success : get_error_(), std::memory_order_relaxed);
    return surface;
}

unsigned int AngleEglBridge::GuestQueryDisplayAttrib(
    void* display, int attribute, std::intptr_t* value) noexcept {
    const winand::GuestFsScope fs;
    if (!fs.active() || display != display_ || !query_display_attrib_) {
        last_error_.store(egl_bad_display, std::memory_order_relaxed);
        return 0;
    }
    const auto success = query_display_attrib_(display_, attribute, value);
    last_error_.store(success ? egl_success : get_error_(), std::memory_order_relaxed);
    return success;
}

unsigned int AngleEglBridge::GuestQueryDeviceAttrib(
    void* device, int attribute, std::intptr_t* value) noexcept {
    const winand::GuestFsScope fs;
    if (!fs.active() || !device || !query_device_attrib_) {
        last_error_.store(egl_bad_attribute, std::memory_order_relaxed);
        return 0;
    }
    const auto success = query_device_attrib_(device, attribute, value);
    last_error_.store(success ? egl_success : get_error_(), std::memory_order_relaxed);
    return success;
}

void AngleEglBridge::GuestGlClearColor(float red, float green, float blue, float alpha) noexcept {
    const winand::GuestFsScope fs;
    if (!fs.active() || !gl_clear_color_) return;
    gl_clear_color_(red, green, blue, alpha);
}

void AngleEglBridge::GuestGlClear(unsigned int mask) noexcept {
    const winand::GuestFsScope fs;
    if (!fs.active() || !gl_clear_) return;
    gl_clear_(mask);
}

void AngleEglBridge::GuestGlFinish() noexcept {
    const winand::GuestFsScope fs;
    if (!fs.active() || !gl_finish_) return;
    gl_finish_();
}

void AngleEglBridge::GuestGlFlush() noexcept {
    const winand::GuestFsScope fs;
    if (!fs.active() || !gl_flush_) return;
    gl_flush_();
}

AngleEglBridge* AngleEglBridge::Active() noexcept {
    return active_bridge.load(std::memory_order_acquire);
}

void* WINAND_GUEST_EGL_ABI AngleEglBridge::GuestGetDisplayEntry(void* native_display) noexcept {
    const winand::GuestFsScope fs;
    auto* bridge = Active();
    if (!fs.active() || !bridge) return nullptr;
    return bridge->GuestGetDisplay(native_display);
}

unsigned int WINAND_GUEST_EGL_ABI AngleEglBridge::GuestInitializeEntry(
    void* display, int* major, int* minor) noexcept {
    auto* bridge = Active();
    return bridge ? bridge->GuestInitialize(display, major, minor) : 0;
}

const char* WINAND_GUEST_EGL_ABI AngleEglBridge::GuestQueryStringEntry(void* display, int name) noexcept {
    auto* bridge = Active();
    return bridge ? bridge->GuestQueryString(display, name) : nullptr;
}

int WINAND_GUEST_EGL_ABI AngleEglBridge::GuestGetErrorEntry() noexcept {
    auto* bridge = Active();
    if (!bridge) return egl_success;
    const auto error = bridge->last_error_.exchange(egl_success, std::memory_order_relaxed);
    if (error != egl_success) return error;
    const winand::GuestFsScope fs;
    return fs.active() && bridge->get_error_ ? bridge->get_error_() : egl_success;
}

void* WINAND_GUEST_EGL_ABI AngleEglBridge::GuestGetProcAddressEntry(const char* name) noexcept {
    auto* bridge = Active();
    return bridge ? bridge->GuestGetProcAddress(name) : nullptr;
}

unsigned int WINAND_GUEST_EGL_ABI AngleEglBridge::GuestChooseConfigEntry(
    void* display, const int* attributes, void** configs, int size, int* count) noexcept {
    auto* bridge = Active();
    return bridge ? bridge->GuestChooseConfig(display, attributes, configs, size, count) : 0;
}

unsigned int WINAND_GUEST_EGL_ABI AngleEglBridge::GuestBindApiEntry(unsigned int api) noexcept {
    auto* bridge = Active();
    return bridge ? bridge->GuestBindApi(api) : 0;
}

void* WINAND_GUEST_EGL_ABI AngleEglBridge::GuestCreateContextEntry(
    void* display, void* config, void* share, const int* attributes) noexcept {
    auto* bridge = Active();
    return bridge ? bridge->GuestCreateContext(display, config, share, attributes) : nullptr;
}

void* WINAND_GUEST_EGL_ABI AngleEglBridge::GuestCreatePbufferSurfaceEntry(
    void* display, void* config, const int* attributes) noexcept {
    auto* bridge = Active();
    return bridge ? bridge->GuestCreatePbufferSurface(display, config, attributes) : nullptr;
}

unsigned int WINAND_GUEST_EGL_ABI AngleEglBridge::GuestMakeCurrentEntry(
    void* display, void* draw, void* read, void* context) noexcept {
    auto* bridge = Active();
    return bridge ? bridge->GuestMakeCurrent(display, draw, read, context) : 0;
}

unsigned int WINAND_GUEST_EGL_ABI AngleEglBridge::GuestSwapBuffersEntry(
    void* display, void* surface) noexcept {
    auto* bridge = Active();
    return bridge ? bridge->GuestSwapBuffers(display, surface) : 0;
}

unsigned int WINAND_GUEST_EGL_ABI AngleEglBridge::GuestQuerySurfacePointerEntry(
    void* display, void* surface, int attribute, void** value) noexcept {
    auto* bridge = Active();
    return bridge ? bridge->GuestQuerySurfacePointer(display, surface, attribute, value) : 0;
}

unsigned int WINAND_GUEST_EGL_ABI AngleEglBridge::GuestQueryContextEntry(
    void* display, void* context, int attribute, int* value) noexcept {
    auto* bridge = Active();
    return bridge ? bridge->GuestQueryContext(display, context, attribute, value) : 0;
}

void* WINAND_GUEST_EGL_ABI AngleEglBridge::GuestGetCurrentDisplayEntry() noexcept {
    auto* bridge = Active();
    return bridge ? bridge->GuestGetCurrentDisplay() : nullptr;
}

void* WINAND_GUEST_EGL_ABI AngleEglBridge::GuestGetCurrentContextEntry() noexcept {
    auto* bridge = Active();
    return bridge ? bridge->GuestGetCurrentContext() : nullptr;
}

unsigned int WINAND_GUEST_EGL_ABI AngleEglBridge::GuestGetConfigAttribEntry(
    void* display, void* config, int attribute, int* value) noexcept {
    auto* bridge = Active();
    return bridge ? bridge->GuestGetConfigAttrib(display, config, attribute, value) : 0;
}

unsigned int WINAND_GUEST_EGL_ABI AngleEglBridge::GuestDestroyContextEntry(
    void* display, void* context) noexcept {
    auto* bridge = Active();
    return bridge ? bridge->GuestDestroyContext(display, context) : 0;
}

unsigned int WINAND_GUEST_EGL_ABI AngleEglBridge::GuestDestroySurfaceEntry(
    void* display, void* surface) noexcept {
    auto* bridge = Active();
    return bridge ? bridge->GuestDestroySurface(display, surface) : 0;
}

unsigned int WINAND_GUEST_EGL_ABI AngleEglBridge::GuestTerminateEntry(void* display) noexcept {
    auto* bridge = Active();
    return bridge ? bridge->GuestTerminate(display) : 0;
}

unsigned int WINAND_GUEST_EGL_ABI AngleEglBridge::GuestReleaseThreadEntry() noexcept {
    auto* bridge = Active();
    return bridge ? bridge->GuestReleaseThread() : 0;
}

unsigned int WINAND_GUEST_EGL_ABI AngleEglBridge::GuestSwapIntervalEntry(
    void* display, int interval) noexcept {
    auto* bridge = Active();
    return bridge ? bridge->GuestSwapInterval(display, interval) : 0;
}

unsigned int WINAND_GUEST_EGL_ABI AngleEglBridge::GuestQuerySurfaceEntry(
    void* display, void* surface, int attribute, int* value) noexcept {
    auto* bridge = Active();
    return bridge ? bridge->GuestQuerySurface(display, surface, attribute, value) : 0;
}

unsigned int WINAND_GUEST_EGL_ABI AngleEglBridge::GuestSurfaceAttribEntry(
    void* display, void* surface, int attribute, int value) noexcept {
    auto* bridge = Active();
    return bridge ? bridge->GuestSurfaceAttrib(display, surface, attribute, value) : 0;
}

void* WINAND_GUEST_EGL_ABI AngleEglBridge::GuestCreateImageEntry(
    void* display, void* context, unsigned int target, void* buffer,
    const int* attributes) noexcept {
    auto* bridge = Active();
    return bridge ? bridge->GuestCreateImage(display, context, target, buffer, attributes) : nullptr;
}

unsigned int WINAND_GUEST_EGL_ABI AngleEglBridge::GuestDestroyImageEntry(
    void* display, void* image) noexcept {
    auto* bridge = Active();
    return bridge ? bridge->GuestDestroyImage(display, image) : 0;
}

void* WINAND_GUEST_EGL_ABI AngleEglBridge::GuestCreateSyncEntry(
    void* display, unsigned int type, const int* attributes) noexcept {
    auto* bridge = Active();
    return bridge ? bridge->GuestCreateSync(display, type, attributes) : nullptr;
}

unsigned int WINAND_GUEST_EGL_ABI AngleEglBridge::GuestDestroySyncEntry(
    void* display, void* sync) noexcept {
    auto* bridge = Active();
    return bridge ? bridge->GuestDestroySync(display, sync) : 0;
}

unsigned int WINAND_GUEST_EGL_ABI AngleEglBridge::GuestClientWaitSyncEntry(
    void* display, void* sync, int flags, std::uint64_t timeout) noexcept {
    auto* bridge = Active();
    return bridge ? bridge->GuestClientWaitSync(display, sync, flags, timeout) : 0x30F7;
}

unsigned int WINAND_GUEST_EGL_ABI AngleEglBridge::GuestWaitSyncEntry(
    void* display, void* sync, int flags) noexcept {
    auto* bridge = Active();
    return bridge ? bridge->GuestWaitSync(display, sync, flags) : 0;
}

unsigned int WINAND_GUEST_EGL_ABI AngleEglBridge::GuestSetDamageRegionEntry(
    void* display, void* surface, const int* rectangles, int count) noexcept {
    auto* bridge = Active();
    return bridge ? bridge->GuestSetDamageRegion(display, surface, rectangles, count) : 0;
}

unsigned int WINAND_GUEST_EGL_ABI AngleEglBridge::GuestSwapBuffersWithDamageEntry(
    void* display, void* surface, const int* rectangles, int count) noexcept {
    auto* bridge = Active();
    return bridge ? bridge->GuestSwapBuffersWithDamage(
        display, surface, rectangles, count) : 0;
}

void* WINAND_GUEST_EGL_ABI AngleEglBridge::GuestCreatePbufferFromClientBufferEntry(
    void* display, unsigned int buffer_type, void* buffer, void* config,
    const int* attributes) noexcept {
    auto* bridge = Active();
    return bridge ? bridge->GuestCreatePbufferFromClientBuffer(
        display, buffer_type, buffer, config, attributes) : nullptr;
}

unsigned int WINAND_GUEST_EGL_ABI AngleEglBridge::GuestQueryDisplayAttribEntry(
    void* display, int attribute, std::intptr_t* value) noexcept {
    auto* bridge = Active();
    return bridge ? bridge->GuestQueryDisplayAttrib(display, attribute, value) : 0;
}

unsigned int WINAND_GUEST_EGL_ABI AngleEglBridge::GuestQueryDeviceAttribEntry(
    void* device, int attribute, std::intptr_t* value) noexcept {
    auto* bridge = Active();
    return bridge ? bridge->GuestQueryDeviceAttrib(device, attribute, value) : 0;
}

void WINAND_GUEST_EGL_ABI AngleEglBridge::GuestGlClearColorEntry(
    float red, float green, float blue, float alpha) noexcept {
    if (auto* bridge = Active()) bridge->GuestGlClearColor(red, green, blue, alpha);
}

void WINAND_GUEST_EGL_ABI AngleEglBridge::GuestGlClearEntry(unsigned int mask) noexcept {
    if (auto* bridge = Active()) bridge->GuestGlClear(mask);
}

void WINAND_GUEST_EGL_ABI AngleEglBridge::GuestGlFinishEntry() noexcept {
    if (auto* bridge = Active()) bridge->GuestGlFinish();
}

void WINAND_GUEST_EGL_ABI AngleEglBridge::GuestGlFlushEntry() noexcept {
    if (auto* bridge = Active()) bridge->GuestGlFlush();
}

} // namespace winand::runtime

#undef WINAND_GUEST_EGL_ABI
