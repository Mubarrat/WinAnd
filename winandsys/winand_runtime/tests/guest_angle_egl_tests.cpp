#include "angle_egl_bridge.h"
#include "art_guest_symbol_resolver.h"
#include "elf_image.h"
#include "guest_execution_admission_test_helpers.h"

#include <d3d11.h>
#include <d3d11_4.h>
#include <dxgi1_2.h>
#include <dcomp.h>
#include <wrl/client.h>

#include <cstdio>
#include <cstdlib>
#include <array>
#include <atomic>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {

void Check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

std::vector<char> ReadFile(const char* path) {
    std::ifstream stream(path, std::ios::binary);
    Check(static_cast<bool>(stream), "Cannot open guest EGL fixture");
    return {std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
}

void VerifyHostTextureContainsGuestRender(ID3D11Device* device, ID3D11Texture2D* texture) {
    D3D11_TEXTURE2D_DESC description{};
    texture->GetDesc(&description);
    description.Usage = D3D11_USAGE_STAGING;
    description.BindFlags = 0;
    description.MiscFlags = 0;
    description.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> staging;
    Check(SUCCEEDED(device->CreateTexture2D(&description, nullptr, &staging)),
          "Could not create test-only staging texture");
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context;
    device->GetImmediateContext(&context);
    Check(context != nullptr, "Host D3D11 device has no immediate context");
    context->CopyResource(staging.Get(), texture);
    D3D11_QUERY_DESC query_description{D3D11_QUERY_EVENT, 0};
    Microsoft::WRL::ComPtr<ID3D11Query> query;
    Check(SUCCEEDED(device->CreateQuery(&query_description, &query)),
          "Could not create host completion query");
    context->End(query.Get());
    context->Flush();
    BOOL completed = FALSE;
    HRESULT result = S_FALSE;
    for (int attempt = 0; attempt < 200 && result == S_FALSE; ++attempt) {
        result = context->GetData(query.Get(), &completed, sizeof(completed),
                                  D3D11_ASYNC_GETDATA_DONOTFLUSH);
        if (result == S_FALSE) Sleep(1);
    }
    Check(SUCCEEDED(result) && completed, "Host D3D query did not complete");
    D3D11_MAPPED_SUBRESOURCE mapped{};
    Check(SUCCEEDED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)),
          "Could not inspect the test-only rendered texture capture");
    const auto* pixel = static_cast<const unsigned char*>(mapped.pData) +
        (description.Height / 2) * mapped.RowPitch + (description.Width / 2) * 4;
    const bool expected_color = std::abs(static_cast<int>(pixel[0]) - 32) <= 2 &&
        std::abs(static_cast<int>(pixel[1]) - 64) <= 2 &&
        std::abs(static_cast<int>(pixel[2]) - 191) <= 2 && pixel[3] == 255;
    context->Unmap(staging.Get(), 0);
    Check(expected_color, "Host D3D11 could not consume the completed ANGLE texture contents");
}

} // namespace

int main(int argc, char** argv) {
    try {
        Check(argc == 4, "Usage: winand_guest_angle_egl_tests fixture.so provider.so angle-bin");
        Microsoft::WRL::ComPtr<ID3D11Device> device;
        D3D_FEATURE_LEVEL feature_level{};
        const auto create_result = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
            D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION,
            &device, &feature_level, nullptr);
        Check(SUCCEEDED(create_result), "Could not create the host D3D11 device");
        D3D11_TEXTURE2D_DESC host_texture_description{};
        host_texture_description.Width = 32;
        host_texture_description.Height = 32;
        host_texture_description.MipLevels = 1;
        host_texture_description.ArraySize = 1;
        host_texture_description.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        host_texture_description.SampleDesc.Count = 1;
        host_texture_description.Usage = D3D11_USAGE_DEFAULT;
        host_texture_description.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        Microsoft::WRL::ComPtr<ID3D11Texture2D> host_texture;
        Check(SUCCEEDED(device->CreateTexture2D(&host_texture_description, nullptr, &host_texture)),
              "Could not create the host render texture");

        winand::runtime::AngleEglBridge bridge(argv[3]);
        std::wstring error;
        if (!bridge.Initialize(device.Get(), error)) {
            std::wcerr << L"ANGLE EGL initialization failed: " << error << L'\n';
            throw std::runtime_error("ANGLE EGL initialization failed with the host device");
        }
        Check(bridge.ResolveGuestSymbol("eglGetProcAddress") != nullptr &&
              bridge.ResolveGuestSymbol("eglCreatePbufferFromClientBuffer") != nullptr &&
              bridge.ResolveGuestSymbol("glClearColor") != nullptr,
              "ANGLE guest resolver omitted a supported EGL/GLES wrapper");
        const auto bionic = GetModuleHandleW(L"libbionic-win.dll");
        Check(winand::runtime::ResolveArtGuestSymbol("eglGetProcAddress", {}, false,
                  bionic, &bridge) != nullptr,
              "ART guest resolver did not consult the ANGLE EGL bridge");
        Check(winand::runtime::ResolveArtGuestSymbol("glWinAndUnsupportedProbe", {}, false,
                  bionic, &bridge) == nullptr,
              "ANGLE guest resolver accepted an unsupported GLES import");
        const auto dependency_bytes = ReadFile(argv[2]);
        winand::elf::Image graphics_dependency(dependency_bytes,
            winand::runtime::test::CreateVerifiedEmptyAdmission(dependency_bytes));
        const std::array<const winand::elf::Image*, 1> graphics_dependencies{
            &graphics_dependency};
        Check(!winand::runtime::ShouldUseAngleProviderForImporter("libhwui.so", false),
              "ANGLE provider policy overrode guest dependencies outside GPU mode");
        Check(!winand::runtime::ShouldUseAngleProviderForImporter("libgui.so", true),
              "ANGLE provider policy overrode a non-HWUI system library");
        Check(winand::runtime::ShouldUseAngleProviderForImporter("libhwui.so", true),
              "ANGLE provider policy did not select a supported HWUI import in GPU mode");
        const auto dependency_symbol = graphics_dependency.FindSymbol("eglGetProcAddress");
        const auto angle_symbol = bridge.ResolveGuestSymbol("eglGetProcAddress");
        Check(dependency_symbol && angle_symbol && dependency_symbol != angle_symbol,
              "Provider-priority fixture did not expose distinct guest and ANGLE providers");
        Check(winand::runtime::ResolveArtGuestSymbol("eglGetProcAddress",
                  graphics_dependencies, false, bionic, &bridge, false) == dependency_symbol,
              "Default ART symbol resolution changed guest dependency precedence");
        Check(winand::runtime::ResolveArtGuestSymbol("eglGetProcAddress",
                  graphics_dependencies, false, bionic, &bridge, true) == angle_symbol,
              "GPU provider policy did not route the supported import to ANGLE first");
        Check(winand::runtime::ResolveArtGuestSymbol("glWinAndUnsupportedProbe",
                  graphics_dependencies, false, bionic, &bridge, true) == nullptr,
              "GPU provider policy silently mixed an unsupported GLES import from a guest library");
        const auto bytes = ReadFile(argv[1]);
        winand::elf::Image image(bytes,
            winand::runtime::test::CreateVerifiedEmptyAdmission(bytes),
            [&](std::string_view symbol) {
            return winand::runtime::ResolveArtGuestSymbol(symbol, {}, symbol == "memcpy",
                bionic, &bridge);
        });
        using GuestCall = int (__attribute__((sysv_abi)) *)(void);
        const auto call = reinterpret_cast<GuestCall>(image.FindFunction("guest_angle_egl_fixture"));
        Check(call != nullptr, "Guest EGL fixture export is missing");
        Check(call() == 105, "Guest EGL calls did not initialize the D3D11 EGL display");
        using EntryPointAudit = int (__attribute__((sysv_abi)) *)(void);
        const auto entry_point_audit = reinterpret_cast<EntryPointAudit>(
            image.FindFunction("guest_angle_egl_core_entry_points"));
        Check(entry_point_audit != nullptr, "Guest EGL core-entrypoint audit is missing");
        Check(entry_point_audit() == 0,
              "ANGLE bridge does not expose all audited EGL core entry points");
        const auto sync_image_audit = reinterpret_cast<EntryPointAudit>(
            image.FindFunction("guest_angle_egl_sync_image_entry_points"));
        Check(sync_image_audit != nullptr, "Guest EGL sync/image-entrypoint audit is missing");
        Check(sync_image_audit() == 0,
              "ANGLE bridge does not expose all audited EGL sync/image entry points");
        using HostDeviceEntryPoints = unsigned int (__attribute__((sysv_abi)) *)(void);
        const auto entry_points = reinterpret_cast<HostDeviceEntryPoints>(
            image.FindFunction("guest_angle_host_device_entry_points"));
        Check(entry_points != nullptr, "Guest ANGLE host-device fixture export is missing");
        Check(entry_points() == 0,
              "ANGLE guest bridge does not expose host-device texture EGL entry points");
        using RenderHostTexture = int (__attribute__((sysv_abi)) *)(void*, void*, int);
        const auto render_host_texture = reinterpret_cast<RenderHostTexture>(
            image.FindFunction("guest_angle_render_host_texture"));
        Check(render_host_texture != nullptr, "Guest host-texture render export is missing");
        Microsoft::WRL::ComPtr<ID3D11DeviceContext> context;
        device->GetImmediateContext(&context);
        Check(context != nullptr, "Host D3D11 device has no immediate context");
        Microsoft::WRL::ComPtr<ID3D11Multithread> multithread;
        Check(SUCCEEDED(context.As(&multithread)) && multithread != nullptr,
              "Host D3D11 context does not expose ID3D11Multithread");
        multithread->SetMultithreadProtected(TRUE);
        Check(multithread->GetMultithreadProtected() == TRUE,
              "Host D3D11 immediate-context protection could not be enabled");
        D3D11_TEXTURE2D_DESC concurrent_copy_description = host_texture_description;
        concurrent_copy_description.BindFlags = 0;
        Microsoft::WRL::ComPtr<ID3D11Texture2D> concurrent_copy;
        Check(SUCCEEDED(device->CreateTexture2D(
                  &concurrent_copy_description, nullptr, &concurrent_copy)),
              "Could not create the concurrent D3D11 copy target");
        std::atomic<bool> render_failed{false};
        std::thread guest_render_thread([&] {
            for (int index = 0; index < 12; ++index) {
                if (render_host_texture(device.Get(), host_texture.Get(), 32) != 0) {
                    render_failed.store(true, std::memory_order_release);
                    break;
                }
            }
        });
        for (int index = 0; index < 12; ++index) {
            context->CopyResource(concurrent_copy.Get(), host_texture.Get());
            context->Flush();
        }
        guest_render_thread.join();
        Check(!render_failed.load(std::memory_order_acquire),
              "Concurrent guest ANGLE rendering failed while the host used the immediate context");
        // Draw into the exact buffer owned by the DirectComposition visual.
        using Microsoft::WRL::ComPtr;
        ComPtr<IDXGIDevice> dxgi;
        ComPtr<IDXGIAdapter> adapter;
        ComPtr<IDXGIFactory2> factory;
        ComPtr<IDXGISwapChain1> chain;
        ComPtr<IDCompositionDevice> compositor;
        ComPtr<IDCompositionVisual> visual;
        DXGI_SWAP_CHAIN_DESC1 desc{};
        desc.Width = desc.Height = 32;
        desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        desc.BufferCount = 2;
        desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
        desc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
        Check(SUCCEEDED(device.As(&dxgi)) && SUCCEEDED(dxgi->GetAdapter(&adapter)) &&
              SUCCEEDED(adapter->GetParent(IID_PPV_ARGS(&factory))) &&
              SUCCEEDED(factory->CreateSwapChainForComposition(device.Get(), &desc, nullptr, &chain)) &&
              SUCCEEDED(DCompositionCreateDevice(dxgi.Get(), IID_PPV_ARGS(&compositor))) &&
              SUCCEEDED(compositor->CreateVisual(&visual)) &&
              SUCCEEDED(visual->SetContent(chain.Get())) && SUCCEEDED(compositor->Commit()),
              "Cannot create DirectComposition visual for guest rendering");
        for (int index = 0; index < 3; ++index) {
            ComPtr<ID3D11Texture2D> buffer;
            Check(SUCCEEDED(chain->GetBuffer(0, IID_PPV_ARGS(&buffer))), "Get composition buffer");
            Check(render_host_texture(device.Get(), buffer.Get(), 32) == 0, "Guest direct render failed");
            buffer.Reset();
            Check(SUCCEEDED(chain->Present(0, 0)), "DirectComposition present failed");
        }
        Check(SUCCEEDED(chain->ResizeBuffers(0, 32, 32, DXGI_FORMAT_UNKNOWN, 0)),
              "ANGLE retained a DirectComposition buffer");
        VerifyHostTextureContainsGuestRender(device.Get(), host_texture.Get());
        using Render = void* (__attribute__((sysv_abi)) *)(void);
        const auto render = reinterpret_cast<Render>(
            image.FindFunction("guest_angle_render_fixture"));
        Check(render != nullptr, "Guest EGL render fixture export is missing");
        const auto share_handle = render();
        Check(share_handle != nullptr, "Guest EGL/GLES fixture did not produce a D3D share handle");
        Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
        Check(SUCCEEDED(device->OpenSharedResource(
            share_handle, IID_PPV_ARGS(&texture))), "Host D3D11 device could not open guest EGL texture");
        D3D11_TEXTURE2D_DESC description{};
        texture->GetDesc(&description);
        Check(description.Width == 32 && description.Height == 32,
              "Guest EGL texture dimensions were not preserved by D3D sharing");
        Check(description.Format == DXGI_FORMAT_B8G8R8A8_UNORM,
              "Guest EGL texture format does not match the DirectComposition swap-chain format");
        bridge.BindComposition(chain.Get());
        const auto swap_host_window = reinterpret_cast<EntryPointAudit>(
            image.FindFunction("guest_angle_swap_host_window_surface"));
        Check(swap_host_window != nullptr, "Guest host-window swap export is missing");
        const auto swaps_before = bridge.swaps();
        const auto readbacks_before = bridge.readbacks();
        Check(swap_host_window() == 0,
              "Guest eglSwapBuffers failed for the DirectComposition host surface");
        Check(bridge.WaitForSwap(swaps_before, std::chrono::milliseconds(0)) &&
              !bridge.WaitForSwap(swaps_before + 1, std::chrono::milliseconds(1)),
              "Swap wait lost a completed frame or accepted a stale one");
        Check(bridge.swaps() == swaps_before + 1,
              "A guest eglSwapBuffers did not signal a completed host composition frame");
        Check(bridge.readbacks() == readbacks_before,
              "Direct host-surface presentation performed a GPU readback");
        Check(SUCCEEDED(chain->Present(0, 0)), "Direct guest frame could not be presented");
        const auto shutdown = reinterpret_cast<EntryPointAudit>(
            image.FindFunction("guest_angle_shutdown"));
        Check(shutdown != nullptr, "Guest ANGLE shutdown export is missing");
        Check(shutdown() == 0, "Guest EGL terminate/release-thread wrappers failed");
        std::puts("Guest EGL/GLES rendered and swapped a host D3D11 composition buffer without readback");
        return 0;
    } catch (const std::exception& failure) {
        std::fprintf(stderr, "guest ANGLE EGL test failed: %s\n", failure.what());
        return 1;
    }
}
