#pragma once

#include <filesystem>
#include <memory>
#include <string>
#include <vector>
#include "export.h"

namespace winand::runtime {

class JavaVmSession {
public:
    using DestroyFunction = int (BIONIC_CALL *)(void*);

    JavaVmSession(void* vm, void* env, DestroyFunction destroy) noexcept;
    ~JavaVmSession();
    JavaVmSession(const JavaVmSession&) = delete;
    JavaVmSession& operator=(const JavaVmSession&) = delete;

    int Destroy() noexcept;
    void* NewGlobalReference(void* local_reference) const noexcept;
    void DeleteGlobalReference(void* global_reference) const noexcept;
    void* vm() const noexcept { return vm_; }
    void* env() const noexcept { return env_; }
    void* activity_thread() const noexcept { return activity_thread_; }
    void* system_context() const noexcept { return system_context_; }
    void* app_class_loader() const noexcept { return app_class_loader_; }
    void* launcher_activity() const noexcept { return launcher_activity_; }
    void SetActivityObjects(void* activity_thread, void* system_context) noexcept;
    void SetAppObjects(void* class_loader, void* launcher_activity) noexcept;

private:
    void* vm_ = nullptr;
    void* env_ = nullptr;
    DestroyFunction destroy_ = nullptr;
    void* activity_thread_ = nullptr;
    void* system_context_ = nullptr;
    void* app_class_loader_ = nullptr;
    void* launcher_activity_ = nullptr;
};

struct AppStartup {
    std::vector<std::filesystem::path> apk_files;
    std::filesystem::path optimized_directory;
    std::filesystem::path native_library_directory;
    std::wstring package_id;
    std::wstring launcher_activity;
    std::wstring application_class;
    std::uint32_t application_theme = 0;
    std::uint32_t activity_theme = 0;
    std::uint32_t target_sdk_version = 0;
};

std::wstring StartJavaVm(const std::filesystem::path& system, void* entry,
                         void* register_framework, const AppStartup* app,
                         std::unique_ptr<JavaVmSession>& session,
                         bool& system_context_created, bool& activity_resumed);

} // namespace winand::runtime
