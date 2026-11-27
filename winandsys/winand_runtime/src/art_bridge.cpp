#include "android_engine.h"

#include "elf_image.h"
#include "encoding.h"
#include "package_file.h"

#include <algorithm>
#include <filesystem>
#include <string>

namespace {

int Fail(wchar_t* error, std::uint32_t capacity, std::wstring_view message, int code) {
    if (error && capacity) {
        const auto length = std::min<std::size_t>(capacity - 1, message.size());
        std::copy_n(message.data(), length, error);
        error[length] = L'\0';
    }
    return code;
}

int WINAPI Start(const WinAndGuestV1* guest, void** session, wchar_t* error, std::uint32_t capacity) {
    if (!guest || !guest->runtime_folder || !session)
        return Fail(error, capacity, L"Invalid ART bridge launch request.", ERROR_INVALID_PARAMETER);
    *session = nullptr;

    try {
        const auto art = std::filesystem::path(guest->runtime_folder).parent_path() /
            L"system/apex/com.android.art/lib64/libart.so";
        if (!std::filesystem::is_regular_file(art))
            return Fail(error, capacity, L"ART is missing. Expected the staged x86-64 library at:\n" +
                art.wstring(), ERROR_FILE_NOT_FOUND);

        try {
            const winand::PackageFile library(art);
            const winand::elf::Image image(library.bytes());
            if (!image.FindFunction("JNI_CreateJavaVM"))
                return Fail(error, capacity, L"The staged ART library has no JNI_CreateJavaVM export.",
                            ERROR_PROC_NOT_FOUND);
        } catch (const std::exception& failure) {
            return Fail(error, capacity, L"ART could not be loaded:\n" + art.wstring() + L"\n" +
                winand::decode_text(failure.what()), ERROR_NOT_SUPPORTED);
        }
        return Fail(error, capacity, L"ART loaded, but Android VM startup is not implemented.",
                    ERROR_NOT_SUPPORTED);
    } catch (...) {
        return Fail(error, capacity, L"Unable to inspect the staged ART library.", ERROR_INVALID_DATA);
    }
}

// Start returns a failure until the bridge can create an ART session.
void WINAPI Surface(void*, const WinAndSurfaceV1*) {}
void WINAPI Activity(void*, WinAndActivityV1) {}
void WINAPI Input(void*, const WinAndInputV1*) {}
int WINAPI Frame(void*) { return ERROR_NOT_SUPPORTED; }
void WINAPI Stop(void*) {}

const WinAndAndroidEngineV1 engine{sizeof(engine), Start, Surface, Activity, Input, Frame, Stop};

} // namespace

extern "C" __declspec(dllexport) const WinAndAndroidEngineV1* WINAPI WinAndGetAndroidEngineV1() {
    return &engine;
}
