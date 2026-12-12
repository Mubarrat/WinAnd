#pragma once

#include <Windows.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <string>
#include <string_view>

struct ID3D11Device;
struct IDXGISwapChain1;

namespace winand::runtime {

#if defined(__clang__)
#define WINAND_GUEST_EGL_ABI __attribute__((sysv_abi))
#else
#error WinAnd guest EGL entry points require a compiler with x86-64 SysV ABI support
#endif

// Windows ANGLE entry points use the Microsoft x64 ABI. The guest ELF image
// uses the System V x86-64 ABI, so only explicitly typed guest wrappers are
// returned from ResolveGuestSymbol.
class AngleEglBridge final {
public:
    explicit AngleEglBridge(std::filesystem::path runtime_directory);
    ~AngleEglBridge();
    AngleEglBridge(const AngleEglBridge&) = delete;
    AngleEglBridge& operator=(const AngleEglBridge&) = delete;

    bool Initialize(std::wstring& error) noexcept;
    bool Initialize(ID3D11Device* host_device, std::wstring& error) noexcept;
    void BindComposition(IDXGISwapChain1* chain) noexcept;
    std::uint64_t swaps() const noexcept { return swaps_.load(); }
    bool WaitForSwap(std::uint64_t previous, std::chrono::milliseconds timeout);
    std::uint64_t readbacks() const noexcept { return readbacks_.load(); }
    void* ResolveGuestSymbol(std::string_view symbol) noexcept;

private:
    using InitializeFn = unsigned int (WINAPI*)(void*, int*, int*);
    using GetErrorFn = int (WINAPI*)();
    using QueryStringFn = const char* (WINAPI*)(void*, int);
    using GetProcAddressFn = void* (WINAPI*)(const char*);
    using GetPlatformDisplayFn = void* (WINAPI*)(unsigned int, void*, const int*);
    using ChooseConfigFn = unsigned int (WINAPI*)(void*, const int*, void**, int, int*);
    using BindApiFn = unsigned int (WINAPI*)(unsigned int);
    using MakeCurrentFn = unsigned int (WINAPI*)(void*, void*, void*, void*);
    using CreateSurfaceFn = void* (WINAPI*)(void*, void*, const int*);
    using CreateContextFn = void* (WINAPI*)(void*, void*, void*, const int*);
    using SwapBuffersFn = unsigned int (WINAPI*)(void*, void*);
    using QuerySurfacePointerFn = unsigned int (WINAPI*)(void*, void*, int, void**);
    using QueryContextFn = unsigned int (WINAPI*)(void*, void*, int, int*);
    using GetCurrentDisplayFn = void* (WINAPI*)();
    using GetCurrentContextFn = void* (WINAPI*)();
    using GetConfigAttribFn = unsigned int (WINAPI*)(void*, void*, int, int*);
    using DestroyContextFn = unsigned int (WINAPI*)(void*, void*);
    using DestroySurfaceFn = unsigned int (WINAPI*)(void*, void*);
    using TerminateFn = unsigned int (WINAPI*)(void*);
    using ReleaseThreadFn = unsigned int (WINAPI*)();
    using SwapIntervalFn = unsigned int (WINAPI*)(void*, int);
    using QuerySurfaceFn = unsigned int (WINAPI*)(void*, void*, int, int*);
    using SurfaceAttribFn = unsigned int (WINAPI*)(void*, void*, int, int);
    using CreateImageFn = void* (WINAPI*)(void*, void*, unsigned int, void*, const int*);
    using DestroyImageFn = unsigned int (WINAPI*)(void*, void*);
    using CreateSyncFn = void* (WINAPI*)(void*, unsigned int, const int*);
    using DestroySyncFn = unsigned int (WINAPI*)(void*, void*);
    using ClientWaitSyncFn = unsigned int (WINAPI*)(void*, void*, int, std::uint64_t);
    using WaitSyncFn = unsigned int (WINAPI*)(void*, void*, int);
    using SetDamageRegionFn = unsigned int (WINAPI*)(void*, void*, const int*, int);
    using SwapBuffersWithDamageFn = unsigned int (WINAPI*)(void*, void*, const int*, int);
    using CreatePbufferFromClientBufferFn = void* (WINAPI*)(void*, unsigned int, void*, void*, const int*);
    using QueryDisplayAttribFn = unsigned int (WINAPI*)(void*, int, std::intptr_t*);
    using QueryDeviceAttribFn = unsigned int (WINAPI*)(void*, int, std::intptr_t*);
    using CreateDeviceFn = void* (WINAPI*)(unsigned int, void*, const int*);
    using ReleaseDeviceFn = unsigned int (WINAPI*)(void*);
    using GlClearColorFn = void (WINAPI*)(float, float, float, float);
    using GlClearFn = void (WINAPI*)(unsigned int);
    using GlFinishFn = void (WINAPI*)();
    using GlFlushFn = void (WINAPI*)();

    bool InitializeLocked(ID3D11Device* host_device, std::wstring& error);
    void* GuestGetDisplay(void* native_display) noexcept;
    void* GuestGetProcAddress(const char* name) noexcept;
    unsigned int GuestInitialize(void* display, int* major, int* minor) noexcept;
    const char* GuestQueryString(void* display, int name) noexcept;
    unsigned int GuestChooseConfig(void* display, const int* attributes,
                                   void** configs, int size, int* count) noexcept;
    unsigned int GuestBindApi(unsigned int api) noexcept;
    void* GuestCreateContext(void* display, void* config, void* share,
                             const int* attributes) noexcept;
    void* GuestCreatePbufferSurface(void* display, void* config,
                                    const int* attributes) noexcept;
    unsigned int GuestMakeCurrent(void* display, void* draw, void* read,
                                  void* context) noexcept;
    unsigned int GuestSwapBuffers(void* display, void* surface) noexcept;
    unsigned int GuestQuerySurfacePointer(void* display, void* surface,
                                          int attribute, void** value) noexcept;
    unsigned int GuestQueryContext(void* display, void* context, int attribute,
                                   int* value) noexcept;
    void* GuestGetCurrentDisplay() noexcept;
    void* GuestGetCurrentContext() noexcept;
    unsigned int GuestGetConfigAttrib(void* display, void* config,
                                      int attribute, int* value) noexcept;
    unsigned int GuestDestroyContext(void* display, void* context) noexcept;
    unsigned int GuestDestroySurface(void* display, void* surface) noexcept;
    unsigned int GuestTerminate(void* display) noexcept;
    unsigned int GuestReleaseThread() noexcept;
    unsigned int GuestSwapInterval(void* display, int interval) noexcept;
    unsigned int GuestQuerySurface(void* display, void* surface,
                                   int attribute, int* value) noexcept;
    unsigned int GuestSurfaceAttrib(void* display, void* surface,
                                    int attribute, int value) noexcept;
    void* GuestCreateImage(void* display, void* context, unsigned int target,
                           void* buffer, const int* attributes) noexcept;
    unsigned int GuestDestroyImage(void* display, void* image) noexcept;
    void* GuestCreateSync(void* display, unsigned int type,
                         const int* attributes) noexcept;
    unsigned int GuestDestroySync(void* display, void* sync) noexcept;
    unsigned int GuestClientWaitSync(void* display, void* sync, int flags,
                                    std::uint64_t timeout) noexcept;
    unsigned int GuestWaitSync(void* display, void* sync, int flags) noexcept;
    unsigned int GuestSetDamageRegion(void* display, void* surface,
                                      const int* rectangles, int count) noexcept;
    unsigned int GuestSwapBuffersWithDamage(void* display, void* surface,
                                            const int* rectangles, int count) noexcept;
    void* GuestCreatePbufferFromClientBuffer(void* display, unsigned int buffer_type,
                                             void* buffer, void* config,
                                             const int* attributes) noexcept;
    unsigned int GuestQueryDisplayAttrib(void* display, int attribute,
                                         std::intptr_t* value) noexcept;
    unsigned int GuestQueryDeviceAttrib(void* device, int attribute,
                                        std::intptr_t* value) noexcept;
    void GuestGlClearColor(float red, float green, float blue, float alpha) noexcept;
    void GuestGlClear(unsigned int mask) noexcept;
    void GuestGlFinish() noexcept;
    void GuestGlFlush() noexcept;

    static AngleEglBridge* Active() noexcept;
    static void* WINAND_GUEST_EGL_ABI GuestGetDisplayEntry(void* native_display) noexcept;
    static unsigned int WINAND_GUEST_EGL_ABI GuestInitializeEntry(
        void* display, int* major, int* minor) noexcept;
    static const char* WINAND_GUEST_EGL_ABI GuestQueryStringEntry(void* display, int name) noexcept;
    static int WINAND_GUEST_EGL_ABI GuestGetErrorEntry() noexcept;
    static void* WINAND_GUEST_EGL_ABI GuestGetProcAddressEntry(const char* name) noexcept;
    static unsigned int WINAND_GUEST_EGL_ABI GuestChooseConfigEntry(
        void* display, const int* attributes, void** configs, int size, int* count) noexcept;
    static unsigned int WINAND_GUEST_EGL_ABI GuestBindApiEntry(unsigned int api) noexcept;
    static void* WINAND_GUEST_EGL_ABI GuestCreateContextEntry(
        void* display, void* config, void* share, const int* attributes) noexcept;
    static void* WINAND_GUEST_EGL_ABI GuestCreatePbufferSurfaceEntry(
        void* display, void* config, const int* attributes) noexcept;
    static unsigned int WINAND_GUEST_EGL_ABI GuestMakeCurrentEntry(
        void* display, void* draw, void* read, void* context) noexcept;
    static unsigned int WINAND_GUEST_EGL_ABI GuestSwapBuffersEntry(
        void* display, void* surface) noexcept;
    static unsigned int WINAND_GUEST_EGL_ABI GuestQuerySurfacePointerEntry(
        void* display, void* surface, int attribute, void** value) noexcept;
    static unsigned int WINAND_GUEST_EGL_ABI GuestQueryContextEntry(
        void* display, void* context, int attribute, int* value) noexcept;
    static void* WINAND_GUEST_EGL_ABI GuestGetCurrentDisplayEntry() noexcept;
    static void* WINAND_GUEST_EGL_ABI GuestGetCurrentContextEntry() noexcept;
    static unsigned int WINAND_GUEST_EGL_ABI GuestGetConfigAttribEntry(
        void* display, void* config, int attribute, int* value) noexcept;
    static unsigned int WINAND_GUEST_EGL_ABI GuestDestroyContextEntry(
        void* display, void* context) noexcept;
    static unsigned int WINAND_GUEST_EGL_ABI GuestDestroySurfaceEntry(
        void* display, void* surface) noexcept;
    static unsigned int WINAND_GUEST_EGL_ABI GuestTerminateEntry(void* display) noexcept;
    static unsigned int WINAND_GUEST_EGL_ABI GuestReleaseThreadEntry() noexcept;
    static unsigned int WINAND_GUEST_EGL_ABI GuestSwapIntervalEntry(
        void* display, int interval) noexcept;
    static unsigned int WINAND_GUEST_EGL_ABI GuestQuerySurfaceEntry(
        void* display, void* surface, int attribute, int* value) noexcept;
    static unsigned int WINAND_GUEST_EGL_ABI GuestSurfaceAttribEntry(
        void* display, void* surface, int attribute, int value) noexcept;
    static void* WINAND_GUEST_EGL_ABI GuestCreateImageEntry(
        void* display, void* context, unsigned int target, void* buffer,
        const int* attributes) noexcept;
    static unsigned int WINAND_GUEST_EGL_ABI GuestDestroyImageEntry(
        void* display, void* image) noexcept;
    static void* WINAND_GUEST_EGL_ABI GuestCreateSyncEntry(
        void* display, unsigned int type, const int* attributes) noexcept;
    static unsigned int WINAND_GUEST_EGL_ABI GuestDestroySyncEntry(
        void* display, void* sync) noexcept;
    static unsigned int WINAND_GUEST_EGL_ABI GuestClientWaitSyncEntry(
        void* display, void* sync, int flags, std::uint64_t timeout) noexcept;
    static unsigned int WINAND_GUEST_EGL_ABI GuestWaitSyncEntry(
        void* display, void* sync, int flags) noexcept;
    static unsigned int WINAND_GUEST_EGL_ABI GuestSetDamageRegionEntry(
        void* display, void* surface, const int* rectangles, int count) noexcept;
    static unsigned int WINAND_GUEST_EGL_ABI GuestSwapBuffersWithDamageEntry(
        void* display, void* surface, const int* rectangles, int count) noexcept;
    static void* WINAND_GUEST_EGL_ABI GuestCreatePbufferFromClientBufferEntry(
        void* display, unsigned int buffer_type, void* buffer, void* config,
        const int* attributes) noexcept;
    static unsigned int WINAND_GUEST_EGL_ABI GuestQueryDisplayAttribEntry(
        void* display, int attribute, std::intptr_t* value) noexcept;
    static unsigned int WINAND_GUEST_EGL_ABI GuestQueryDeviceAttribEntry(
        void* device, int attribute, std::intptr_t* value) noexcept;
    static void WINAND_GUEST_EGL_ABI GuestGlClearColorEntry(
        float red, float green, float blue, float alpha) noexcept;
    static void WINAND_GUEST_EGL_ABI GuestGlClearEntry(unsigned int mask) noexcept;
    static void WINAND_GUEST_EGL_ABI GuestGlFinishEntry() noexcept;
    static void WINAND_GUEST_EGL_ABI GuestGlFlushEntry() noexcept;

    static void* WINAND_GUEST_EGL_ABI GuestWindowSurface(void*, void*, void*, const int*) noexcept;
    static void WINAND_GUEST_EGL_ABI BeginFrame(void*, void*) noexcept;
    static int WINAND_GUEST_EGL_ABI DupFence(void*, void*) noexcept;
    static void* WINAND_GUEST_EGL_ABI NativeBuffer(void*) noexcept;
    template<class Signature, class Name> struct GlCall;
    IDXGISwapChain1* chain_ = nullptr;
    std::atomic<void*> window_surface_{nullptr};
    std::mutex swap_mutex_;
    std::condition_variable swap_ready_;
    std::atomic<std::uint64_t> swaps_{0}, readbacks_{0};
    std::string window_extensions_;
    std::filesystem::path runtime_directory_;
    HMODULE egl_module_ = nullptr;
    HMODULE gles_module_ = nullptr;
    void* display_ = nullptr;
    InitializeFn initialize_ = nullptr;
    GetErrorFn get_error_ = nullptr;
    QueryStringFn query_string_ = nullptr;
    GetProcAddressFn get_proc_address_ = nullptr;
    GetPlatformDisplayFn get_platform_display_ = nullptr;
    ChooseConfigFn choose_config_ = nullptr;
    BindApiFn bind_api_ = nullptr;
    MakeCurrentFn make_current_ = nullptr;
    CreateSurfaceFn create_pbuffer_surface_ = nullptr;
    CreateContextFn create_context_ = nullptr;
    SwapBuffersFn swap_buffers_ = nullptr;
    QuerySurfacePointerFn query_surface_pointer_ = nullptr;
    QueryContextFn query_context_ = nullptr;
    GetCurrentDisplayFn get_current_display_ = nullptr;
    GetCurrentContextFn get_current_context_ = nullptr;
    GetConfigAttribFn get_config_attrib_ = nullptr;
    DestroyContextFn destroy_context_ = nullptr;
    DestroySurfaceFn destroy_surface_ = nullptr;
    TerminateFn terminate_ = nullptr;
    ReleaseThreadFn release_thread_ = nullptr;
    SwapIntervalFn swap_interval_ = nullptr;
    QuerySurfaceFn query_surface_ = nullptr;
    SurfaceAttribFn surface_attrib_ = nullptr;
    CreateImageFn create_image_ = nullptr;
    DestroyImageFn destroy_image_ = nullptr;
    CreateSyncFn create_sync_ = nullptr;
    DestroySyncFn destroy_sync_ = nullptr;
    ClientWaitSyncFn client_wait_sync_ = nullptr;
    WaitSyncFn wait_sync_ = nullptr;
    SetDamageRegionFn set_damage_region_ = nullptr;
    SwapBuffersWithDamageFn swap_buffers_with_damage_ = nullptr;
    CreatePbufferFromClientBufferFn create_pbuffer_from_client_buffer_ = nullptr;
    QueryDisplayAttribFn query_display_attrib_ = nullptr;
    QueryDeviceAttribFn query_device_attrib_ = nullptr;
    CreateDeviceFn create_device_ = nullptr;
    ReleaseDeviceFn release_device_ = nullptr;
    GlClearColorFn gl_clear_color_ = nullptr;
    GlClearFn gl_clear_ = nullptr;
    GlFinishFn gl_finish_ = nullptr;
    GlFlushFn gl_flush_ = nullptr;
    ID3D11Device* host_device_ = nullptr;
    void* egl_device_ = nullptr;
    bool supports_khr_image_base_ = false;
    bool supports_khr_fence_sync_ = false;
    bool supports_khr_wait_sync_ = false;
    bool supports_khr_partial_update_ = false;
    bool supports_khr_swap_buffers_with_damage_ = false;
    int major_ = 0;
    int minor_ = 0;
    std::atomic<int> last_error_{0x3000}; // EGL_SUCCESS
    mutable std::mutex mutex_;
};

#undef WINAND_GUEST_EGL_ABI

} // namespace winand::runtime
