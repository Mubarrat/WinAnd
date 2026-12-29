#pragma once

#include <filesystem>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>
#include "app_config.h"
#include "export.h"
#include "package_file.h"

namespace winand::runtime {

// Read-only file views warm the boot artifacts before ART creates its image space.
std::vector<std::unique_ptr<winand::PackageFile>> MapArtBootFiles(
    const std::filesystem::path& system);

namespace detail {
bool IsOptionalProcessLifecycleFailure(std::wstring_view initializer_name,
                                       std::wstring_view error) noexcept;
}

class JavaVmSession {
public:
    using DestroyFunction = int (BIONIC_CALL *)(void*);

    JavaVmSession(void* vm, void* env, DestroyFunction destroy,
                  void** android_runtime_vm_slot = nullptr) noexcept;
    ~JavaVmSession();
    JavaVmSession(const JavaVmSession&) = delete;
    JavaVmSession& operator=(const JavaVmSession&) = delete;

    int Destroy() noexcept;
    bool DisableDexClassLoaderReporter(std::wstring& error) const;
    bool SetLoadedApkClassLoaders(void* loaded_apk, void* default_loader,
                                  void* application_loader, std::wstring& error) const;
    bool BindApplication(void* loaded_apk, void* app_context, void* application,
                         std::wstring& error) const;
    bool BindProcess(void* app_info, void* loaded_apk,
                     std::wstring_view process_name, std::wstring& error) const;
    void* NewGlobalReference(void* local_reference) const noexcept;
    void DeleteGlobalReference(void* global_reference) const noexcept;
    void* vm() const noexcept { return vm_; }
    void* env() const noexcept { return env_; }
    void* activity_thread() const noexcept { return activity_thread_; }
    void* system_context() const noexcept { return system_context_; }
    void* app_class_loader() const noexcept { return app_class_loader_; }
    void* launcher_activity() const noexcept { return launcher_activity_; }
    uint64_t activity_generation() const noexcept { return activity_generation_; }
    bool PumpMainLooper(std::wstring& error) const;
    bool ReadChoreographerFrameTimeNanos(std::int64_t& frame_time_nanos,
                                        std::wstring& error) const;
    bool WakeMainLooper(std::wstring& error) const;
    bool StartActivity(std::wstring_view package, std::wstring_view class_name,
                       std::wstring& error);
    void SetActivityObjects(void* activity_thread, void* system_context) noexcept;
    void SetAppObjects(void* class_loader, void* launcher_activity) noexcept;
    bool SetMainLooperObjects(void* looper, void* handler, void* looper_class,
                              void* loop_once,
                              void* enqueue_message, std::int64_t identity,
                              int threshold_override, void* delayed,
                              void* pending) noexcept;

private:
    void* vm_ = nullptr;
    void* env_ = nullptr;
    DestroyFunction destroy_ = nullptr;
    void** android_runtime_vm_slot_ = nullptr;
    int destroy_result_ = 0;
    bool destroy_attempted_ = false;
    void* activity_thread_ = nullptr;
    void* system_context_ = nullptr;
    void* app_class_loader_ = nullptr;
    void* launcher_activity_ = nullptr;
    uint64_t activity_generation_ = 0;
    void* main_looper_ = nullptr;
    void* main_handler_ = nullptr;
    void* looper_class_ = nullptr;
    void* loop_once_ = nullptr;
    void* enqueue_message_ = nullptr;
    void* delayed_message_ = nullptr;
    void* has_message_ = nullptr;
    bool CancelHostTraversals(std::wstring& error) const;
    bool RunScheduledFrame(std::wstring& error) const;
    bool RealViewRoots(std::vector<void*>& roots) const;
    std::int64_t looper_identity_ = 0;
    int looper_threshold_override_ = -1;
};

struct AppStartup {
    std::vector<std::filesystem::path> apk_files;
    std::filesystem::path optimized_directory;
    std::filesystem::path native_library_directory;
    std::filesystem::path data_directory;
    std::wstring package_id;
    std::wstring launcher_activity;
    std::wstring application_class;
    std::uint32_t application_theme = 0;
    std::uint32_t activity_theme = 0;
    std::uint32_t target_sdk_version = 0;
    std::vector<std::wstring> startup_initializers;
    std::optional<std::size_t> parallel_gc_threads;
    std::optional<AppGcCollector> gc_collector;
    bool compiled_app_oat = false;
    bool jit_compilation = false;
    std::optional<std::uint16_t> jit_threshold;
};

bool PrepareAppDataDirectories(const std::filesystem::path& root, std::wstring& error);
std::wstring AppDataGuestPath(std::wstring_view package_id);
std::optional<std::string> BuildArtBootClassPath(
    const std::filesystem::path& system, bool include_framework,
    std::wstring& error);

std::wstring StartJavaVm(const std::filesystem::path& system, void* entry,
                         void* register_framework, void** android_runtime_vm_slot,
                         const AppStartup* app, bool isolated_hwui,
                         std::unique_ptr<JavaVmSession>& session,
                         bool& system_context_created, bool& activity_resumed);

} // namespace winand::runtime
