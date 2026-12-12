#include "framework_session.h"

#include <filesystem>

namespace winand::framework {

namespace {

int ValidateGuest(const WinAndGuestV1& guest, std::wstring& error) {
    if (!guest.runtime_folder || !guest.host_exe || !guest.package_count || !guest.packages ||
        guest.argc < 0 || (guest.argc && !guest.argv)) {
        error = L"Invalid Android framework launch request.";
        return ERROR_INVALID_PARAMETER;
    }
    for (std::uint32_t index = 0; index < guest.package_count; ++index) {
        const auto& package = guest.packages[index];
        if (!package.name || !*package.name || !package.data || !package.size) {
            error = L"An Android package is empty or unavailable.";
            return ERROR_INVALID_DATA;
        }
    }
    return 0;
}

} // namespace

Session::Session() = default;

Session::~Session() {
    Stop();
    if (module_)
        FreeLibrary(module_);
}

void Session::Stop() noexcept {
    if (!session_ || !engine_ || !engine_->stop) return;
    engine_->stop(session_);
    session_ = nullptr;
}

int Session::Start(const WinAndGuestV1& guest, std::wstring& error) {
    if (module_) {
        error = L"The Android framework session has already been started.";
        return ERROR_INVALID_PARAMETER;
    }
    if (const auto status = ValidateGuest(guest, error)) return status;


    const auto bridge = std::filesystem::path(guest.runtime_folder) / L"winand_art_bridge.dll";
    module_ = LoadLibraryExW(bridge.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    if (!module_) {
        const auto code = GetLastError();
        error = L"Android execution is unavailable. Could not load the ART framework bridge (Windows error " +
            std::to_wstring(code) + L"):\n" + bridge.wstring();
        return ERROR_NOT_SUPPORTED;
    }
    const auto get_engine = reinterpret_cast<WinAndGetAndroidEngineV1Fn>(
        GetProcAddress(module_, "WinAndGetAndroidEngineV1"));
    const auto get_engine_v2 = reinterpret_cast<WinAndGetAndroidEngineV2Fn>(
        GetProcAddress(module_, "WinAndGetAndroidEngineV2"));
    const auto get_engine_v3 = reinterpret_cast<WinAndGetAndroidEngineV3Fn>(
        GetProcAddress(module_, "WinAndGetAndroidEngineV3"));
    engine_v3_ = get_engine_v3 ? get_engine_v3() : nullptr;
    if (engine_v3_ && engine_v3_->size >= sizeof(WinAndAndroidEngineV3) &&
        engine_v3_->engine_v2 &&
        engine_v3_->engine_v2->size >= sizeof(WinAndAndroidEngineV2) &&
        engine_v3_->engine_v2->engine_v1) {
        engine_v2_ = engine_v3_->engine_v2;
        engine_ = engine_v2_->engine_v1;
    } else {
        engine_v3_ = nullptr;
        engine_v2_ = get_engine_v2 ? get_engine_v2() : nullptr;
        if (engine_v2_ && engine_v2_->size >= sizeof(WinAndAndroidEngineV2))
            engine_ = engine_v2_->engine_v1;
        if (!engine_) engine_ = get_engine ? get_engine() : nullptr;
    }
    if (!engine_ || engine_->size < sizeof(WinAndAndroidEngineV1) || !engine_->start ||
        !engine_->surface || !engine_->activity || !engine_->input || !engine_->frame || !engine_->stop) {
        error = L"The ART framework bridge does not implement the WinAnd Android engine V1 interface.";
        return ERROR_REVISION_MISMATCH;
    }

    wchar_t diagnostic[1024]{};
    const auto status = engine_->start(&guest, &session_, diagnostic, static_cast<std::uint32_t>(std::size(diagnostic)));
    diagnostic[std::size(diagnostic) - 1] = L'\0';
    if (status || !session_) {
        error = *diagnostic ? diagnostic : L"The Android framework could not start the application.";
        return status ? status : ERROR_INVALID_DATA;
    }
    return 0;
}

void Session::Surface(const WinAndSurfaceV1* surface) const {
    engine_->surface(session_, surface);
}

void Session::TaskSurface(const WinAndTaskSurfaceV3* surface) const {
    if (engine_v3_ && engine_v3_->task_surface)
        engine_v3_->task_surface(session_, surface);
}

void Session::Activity(WinAndActivityV1 state) const {
    engine_->activity(session_, state);
}

void Session::Input(const WinAndInputV1& input) const {
    engine_->input(session_, &input);
}

void Session::Wake() const noexcept {
    if (session_ && engine_v2_ && engine_v2_->size >= sizeof(WinAndAndroidEngineV2) &&
        engine_v2_->wake)
        engine_v2_->wake(session_);
}

bool Session::SupportsWake() const noexcept {
    return engine_v2_ && engine_v2_->size >= sizeof(WinAndAndroidEngineV2) && engine_v2_->wake;
}

int Session::Frame(WinAndFrameV1& frame) const {
    frame = {};
    return engine_->frame(session_, &frame);
}

bool Session::SupportsTaskSurfaces() const noexcept {
    return engine_v3_ && engine_v3_->size >= sizeof(WinAndAndroidEngineV3) &&
        engine_v3_->task_surface && engine_v3_->task_frame;
}

int Session::TaskFrame(WinAndTaskFrameV3& frame) const {
    frame = {};
    if (!SupportsTaskSurfaces()) return ERROR_NOT_SUPPORTED;
    return engine_v3_->task_frame(session_, &frame);
}

} // namespace winand::framework
