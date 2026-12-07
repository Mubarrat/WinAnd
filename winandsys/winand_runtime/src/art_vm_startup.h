#pragma once

#include <filesystem>
#include <memory>
#include <string>

namespace winand::runtime {

class JavaVmSession {
public:
    using DestroyFunction = int (*)(void*);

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
    void SetActivityObjects(void* activity_thread, void* system_context) noexcept;

private:
    void* vm_ = nullptr;
    void* env_ = nullptr;
    DestroyFunction destroy_ = nullptr;
    void* activity_thread_ = nullptr;
    void* system_context_ = nullptr;
};

std::wstring StartJavaVm(const std::filesystem::path& system, void* entry,
                         void* register_framework, std::unique_ptr<JavaVmSession>& session,
                         bool& system_context_created);

} // namespace winand::runtime
