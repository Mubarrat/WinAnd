#pragma once

#include "package_launch.h"

#include <cstdint>

// Borrowed COM pointers. The engine must release back-buffer references when
// notified with a null surface. Engine callbacks are serialized on the Android
// runtime thread; the host presents completed frames on its window thread.
struct WinAndSurfaceV1 {
    HWND window;
    void* d3d11_device;
    void* dxgi_swap_chain;
    std::uint32_t width;
    std::uint32_t height;
};

enum class WinAndPixelFormatV1 : std::uint32_t { Bgra8 = 1, CompositionBackBuffer = 2 };

// Pixels are owned by the Android engine and remain valid until the next frame
// callback. The host consumes each returned frame before requesting another.
struct WinAndFrameV1 {
    // CompositionBackBuffer means the engine has finished drawing directly
    // to buffer 0 and released its references. All CPU pixel fields must be zero.
    const void* pixels = nullptr;
    std::uint64_t byte_count = 0;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::uint32_t row_bytes = 0;
    WinAndPixelFormatV1 format = WinAndPixelFormatV1::Bgra8;
};

enum class WinAndInputKindV1 : std::uint32_t {
    PointerMove, PointerButton, Wheel, Key, Text, PointerLeave,
    TouchDown, TouchMove, TouchUp, TouchCancel // value carries the Windows pointer ID.
};
enum class WinAndActivityV1 : std::uint32_t { Resume, Pause };

struct WinAndInputV1 {
    WinAndInputKindV1 kind;
    std::int32_t x;
    std::int32_t y;
    std::int32_t value;
    // Bits 25..28 snapshot Shift, Alt, Ctrl and Windows on the UI thread.
    // These bits are reserved in a Win32 keyboard message's lParam.
    std::uint32_t modifiers;
};

struct WinAndGuestV1 {
    const wchar_t* host_exe;
    const wchar_t* runtime_folder;
    std::uint32_t package_count;
    const WinAndPackageV1* packages;
    int argc;
    const wchar_t* const* argv;
    const WinAndAppMetadataV1* app_metadata;
};

struct WinAndAndroidEngineV1 {
    std::uint32_t size;
    int (WINAPI* start)(const WinAndGuestV1* guest, void** session, wchar_t* error, std::uint32_t capacity);
    void (WINAPI* surface)(void* session, const WinAndSurfaceV1* surface);
    void (WINAPI* activity)(void* session, WinAndActivityV1 state);
    void (WINAPI* input)(void* session, const WinAndInputV1* event);
    int (WINAPI* frame)(void* session, WinAndFrameV1* frame);
    void (WINAPI* stop)(void* session);
};

// V2 adds a thread-safe wake hook. It may enqueue a Looper message but must
// not dispatch Android application callbacks on the caller's thread.
struct WinAndAndroidEngineV2 {
    std::uint32_t size;
    const WinAndAndroidEngineV1* engine_v1;
    void (WINAPI* wake)(void* session);
};

// V3 adds one task-owned shared D3D11 texture surface. The texture is a
// borrowed ID3D11Texture2D pointer owned by the host for the current surface
// generation. A null pointer in a new surface detaches the previous
// generation. The engine must not retain the pointer after detach and must
// release every reference it obtained on the current surface.
struct WinAndTaskSurfaceV3 {
    std::uint32_t size;
    std::uint32_t task_id;
    std::uint64_t generation;
    void* d3d11_texture;
    std::uint32_t width;
    std::uint32_t height;
};

// DXGI_FORMAT_B8G8R8A8_UNORM for the current per-task GPU texture contract.
inline constexpr std::uint32_t winand_dxgi_format_bgra8 = 87;

enum class WinAndTaskFrameFormatV3 : std::uint32_t {
    SharedD3d11Texture = 1,
};

// A V3 frame identifies the surface generation it completed. All CPU
// pixel fields must be zero; details belongs to the surface contract.
struct WinAndTaskFrameV3 {
    WinAndTaskFrameFormatV3 format;
    std::uint32_t task_id;
    std::uint64_t generation;
    std::uint32_t width;
    std::uint32_t height;
    std::uint32_t dxgi_format;
    std::uint64_t frame_sequence;
};

// V3 keeps the V2 engine table and adds task surface/frame callbacks. The
// callbacks are serialized on the Android runtime thread. A host that
// cannot present a returned V3 frame must still consume/acknowledge it
// through its normal frame protocol before requesting the next frame.
struct WinAndAndroidEngineV3 {
    std::uint32_t size;
    const WinAndAndroidEngineV2* engine_v2;
    void (WINAPI* task_surface)(void* session, const WinAndTaskSurfaceV3* surface);
    int (WINAPI* task_frame)(void* session, WinAndTaskFrameV3* frame);
};

// A future Android engine supplies this entry point in winand_art_bridge.dll.
// All callbacks are synchronous. A successful start returns a non-null session.
using WinAndGetAndroidEngineV1Fn = const WinAndAndroidEngineV1* (WINAPI*)();
using WinAndGetAndroidEngineV2Fn = const WinAndAndroidEngineV2* (WINAPI*)();
using WinAndGetAndroidEngineV3Fn = const WinAndAndroidEngineV3* (WINAPI*)();
