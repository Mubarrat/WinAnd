#include "art_vm_startup.h"

#include <Windows.h>
#include <cstdlib>
#include <cstdint>
#include <cstring>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <source_location>
#include <stdexcept>
#include <string_view>
#include <type_traits>

namespace {

int destroyed = 0;
int destroy_status = 0;
int empty_messages = 0;
int delayed_wakes = 0;
int loop_dispatches = 0;
bool loop_continues = true;
bool java_exception = false;
int get_env_status = 0;
int attach_status = 0;
int detached_threads = 0;
void* current_env = reinterpret_cast<void*>(2);
void* expected_delete_env = nullptr;
void* expected_vm = nullptr;
int deleted_references = 0;
void* dex_reporter_class = reinterpret_cast<void*>(9);
void* dex_reporter_method = reinterpret_cast<void*>(10);
int dex_reporter_calls = 0;
bool dex_reporter_exception = false;
void* loaded_apk_object = reinterpret_cast<void*>(11);
void* loaded_apk_class = reinterpret_cast<void*>(12);
void* default_loader_field = reinterpret_cast<void*>(13);
void* application_loader_field = reinterpret_cast<void*>(14);
void* expected_application_loader = reinterpret_cast<void*>(15);
void* app_context_object = reinterpret_cast<void*>(16);
void* app_context_class = reinterpret_cast<void*>(17);
void* application_object = reinterpret_cast<void*>(18);
void* set_outer_context_method = reinterpret_cast<void*>(19);
void* application_field = reinterpret_cast<void*>(20);
int loaded_apk_field_writes = 0;
int application_binding_steps = 0;
bool application_field_available = true;
void* bound_thread_object = reinterpret_cast<void*>(21);
void* bound_thread_class = reinterpret_cast<void*>(22);
void* bound_data_class = reinterpret_cast<void*>(23);
void* bound_data_object = reinterpret_cast<void*>(24);
void* bound_name_object = reinterpret_cast<void*>(25);
void* bound_constructor = reinterpret_cast<void*>(26);
void* bound_process_field = reinterpret_cast<void*>(27);
void* bound_app_info_field = reinterpret_cast<void*>(28);
void* bound_info_field = reinterpret_cast<void*>(29);
void* bound_thread_field = reinterpret_cast<void*>(30);
void* bound_app_info_object = reinterpret_cast<void*>(31);
int process_binding_steps = 0;
bool bound_field_available = true;

struct TestValue {
    union {
        unsigned char z;
        int i;
        std::int64_t j;
        void* l;
    } value{};
};

void Require(bool condition,
             const std::source_location location = std::source_location::current()) {
    if (!condition) {
        std::fprintf(stderr, "Assertion failed at %s:%u\n",
                     location.file_name(), location.line());
        std::fflush(stderr);
        std::_Exit(1);
    }
}

int BIONIC_CALL Destroy(void* vm) {
    Require(vm == expected_vm);
    ++destroyed;
    return destroy_status;
}

int BIONIC_CALL GetEnv(void* vm, void** env, int version) {
    Require(vm == expected_vm);
    Require(version == 0x00010006);
    if (get_env_status == 0) *env = current_env;
    return get_env_status;
}

int BIONIC_CALL AttachCurrentThread(void* vm, void** env, void*) {
    Require(vm == expected_vm);
    if (attach_status == 0) *env = current_env;
    return attach_status;
}

int BIONIC_CALL DetachCurrentThread(void* vm) {
    Require(vm == expected_vm);
    ++detached_threads;
    return 0;
}

void* BIONIC_CALL NewGlobal(void*, void* object) { return object; }
void BIONIC_CALL DeleteGlobal(void* env, void*) {
    Require(env == expected_delete_env);
    ++deleted_references;
}
void BIONIC_CALL DeleteLocal(void*, void* reference) {
    Require(reference == loaded_apk_class || reference == app_context_class);
}
void* BIONIC_CALL FindDexReporterClass(void*, const char* name) {
    Require(std::strcmp(name, "dalvik/system/BaseDexClassLoader") == 0);
    return dex_reporter_class;
}
void* BIONIC_CALL GetDexReporterMethod(void*, void* type, const char* name, const char* signature) {
    Require(type == dex_reporter_class);
    Require(std::strcmp(name, "setReporter") == 0);
    Require(std::strcmp(signature, "(Ldalvik/system/BaseDexClassLoader$Reporter;)V") == 0);
    return dex_reporter_method;
}
void BIONIC_CALL SetDexReporter(void*, void* type, void* method, const void* arguments) {
    Require(type == dex_reporter_class);
    Require(method == dex_reporter_method);
    Require(static_cast<const TestValue*>(arguments)[0].value.l == nullptr);
    ++dex_reporter_calls;
}
unsigned char BIONIC_CALL HasDexReporterException(void*) {
    return static_cast<unsigned char>(dex_reporter_exception);
}
void* BIONIC_CALL GetObjectClass(void*, void* object) {
    if (object == loaded_apk_object) return loaded_apk_class;
    Require(object == app_context_object);
    return app_context_class;
}
void* BIONIC_CALL GetLoadedApkField(void*, void* type, const char* name, const char* signature) {
    Require(type == loaded_apk_class);
    if (std::strcmp(name, "mApplication") == 0) {
        Require(std::strcmp(signature, "Landroid/app/Application;") == 0);
        return application_field_available ? application_field : nullptr;
    }
    Require(std::strcmp(signature, "Ljava/lang/ClassLoader;") == 0);
    if (std::strcmp(name, "mDefaultClassLoader") == 0) return default_loader_field;
    if (std::strcmp(name, "mClassLoader") == 0) return application_loader_field;
    Require(false);
    return nullptr;
}
void BIONIC_CALL SetLoadedApkField(void*, void* object, void* field, void* value) {
    Require(object == loaded_apk_object);
    if (field == application_field) {
        Require(value == application_object && application_binding_steps == 1);
        application_binding_steps = 2;
        return;
    }
    Require(value == expected_application_loader);
    Require(field == default_loader_field || field == application_loader_field);
    ++loaded_apk_field_writes;
}
void* BIONIC_CALL GetContextMethod(void*, void* type, const char* name, const char* signature) {
    Require(type == app_context_class);
    Require(std::strcmp(name, "setOuterContext") == 0);
    Require(std::strcmp(signature, "(Landroid/content/Context;)V") == 0);
    return set_outer_context_method;
}
void BIONIC_CALL CallSetOuterContext(void*, void* object, void* method, const void* arguments) {
    Require(object == app_context_object && method == set_outer_context_method);
    Require(static_cast<const TestValue*>(arguments)[0].value.l == application_object);
    Require(application_binding_steps == 0);
    application_binding_steps = 1;
}
void* BIONIC_CALL FindBoundClass(void*, const char* name) {
    if (std::strcmp(name, "android/app/ActivityThread") == 0) return bound_thread_class;
    Require(std::strcmp(name, "android/app/ActivityThread$AppBindData") == 0);
    return bound_data_class;
}
void* BIONIC_CALL GetBoundConstructor(void*, void* type, const char* name,
                                      const char* signature) {
    Require(type == bound_data_class && std::strcmp(name, "<init>") == 0);
    Require(std::strcmp(signature, "()V") == 0);
    return bound_constructor;
}
void* BIONIC_CALL NewBoundData(void*, void* type, void* method, const TestValue*) {
    Require(type == bound_data_class && method == bound_constructor);
    return bound_data_object;
}
void* BIONIC_CALL NewBoundName(void*, const std::uint16_t* value, int length) {
    Require(length == 17);
    Require(std::u16string_view(reinterpret_cast<const char16_t*>(value), length) ==
            u"org.breezyweather");
    return bound_name_object;
}
void* BIONIC_CALL GetBoundField(void*, void* type, const char* name, const char* signature) {
    if (type == bound_thread_class) {
        Require(std::strcmp(name, "mBoundApplication") == 0);
        Require(std::strcmp(signature, "Landroid/app/ActivityThread$AppBindData;") == 0);
        return bound_field_available ? bound_thread_field : nullptr;
    }
    Require(type == bound_data_class);
    if (std::strcmp(name, "processName") == 0) {
        Require(std::strcmp(signature, "Ljava/lang/String;") == 0);
        return bound_process_field;
    }
    if (std::strcmp(name, "appInfo") == 0) {
        Require(std::strcmp(signature, "Landroid/content/pm/ApplicationInfo;") == 0);
        return bound_app_info_field;
    }
    Require(std::strcmp(name, "info") == 0);
    Require(std::strcmp(signature, "Landroid/app/LoadedApk;") == 0);
    return bound_info_field;
}
void BIONIC_CALL SetBoundField(void*, void* object, void* field, void* value) {
    const void* objects[] = {bound_data_object, bound_data_object,
                             bound_data_object, bound_thread_object};
    const void* fields[] = {bound_process_field, bound_app_info_field,
                            bound_info_field, bound_thread_field};
    const void* values[] = {bound_name_object, bound_app_info_object,
                            loaded_apk_object, bound_data_object};
    Require(process_binding_steps < 4);
    Require(object == objects[process_binding_steps] &&
            field == fields[process_binding_steps] &&
            value == values[process_binding_steps]);
    ++process_binding_steps;
}
void BIONIC_CALL DeleteBoundLocal(void*, void* reference) {
    Require(reference == bound_name_object || reference == bound_data_object ||
            reference == bound_data_class || reference == bound_thread_class);
}
unsigned char BIONIC_CALL SendEmptyMessage(void*, void* handler, void* method, const void* arguments) {
    Require(handler == reinterpret_cast<void*>(3));
    const auto* values = static_cast<const TestValue*>(arguments);
    if (method == reinterpret_cast<void*>(8)) {
        Require(values[0].value.i == 1);
        return delayed_wakes != 0;
    }
    if (method == reinterpret_cast<void*>(7)) {
        Require(values[0].value.i == 1 && values[1].value.j == 16);
        ++delayed_wakes;
        return 1;
    }
    Require(method == reinterpret_cast<void*>(5));
    Require(static_cast<const TestValue*>(arguments)[0].value.i == 0);
    ++empty_messages;
    return 1;
}
unsigned char BIONIC_CALL LoopOnce(void*, void* type, void* method, const void* arguments) {
    Require(type == reinterpret_cast<void*>(4));
    Require(method == reinterpret_cast<void*>(6));
    const auto* values = static_cast<const TestValue*>(arguments);
    Require(values[0].value.l == reinterpret_cast<void*>(2));
    Require(values[1].value.j == 0x1122334455667788LL);
    Require(values[2].value.i == 17);
    ++loop_dispatches;
    return static_cast<unsigned char>(loop_continues);
}
unsigned char BIONIC_CALL HasJavaException(void*) { return static_cast<unsigned char>(java_exception); }
void BIONIC_CALL ClearJavaException(void*) { java_exception = false; }
void* BIONIC_CALL GetPendingJavaException(void*) {
    return java_exception ? reinterpret_cast<void*>(0x10) : nullptr;
}
void* BIONIC_CALL NewJavaLocalReference(void*, void* reference) { return reference; }
void BIONIC_CALL DeleteJavaReference(void*, void*) {}
void* BIONIC_CALL FindJavaClass(void*, const char* name) {
    if (std::strcmp(name, "android/view/WindowManagerGlobal") == 0) return nullptr;
    // PumpMainLooper's best-effort Choreographer tick also resolves these.
    if (std::strcmp(name, "java/lang/System") == 0 ||
        std::strcmp(name, "android/view/Choreographer") == 0 ||
        std::strcmp(name, "android/view/DisplayEventReceiver$VsyncEventData") == 0 ||
        std::strcmp(name,
            "android/view/DisplayEventReceiver$VsyncEventData$FrameTimeline") == 0)
        return reinterpret_cast<void*>(0x60);
    Require(std::strcmp(name, "android/util/Log") == 0);
    return reinterpret_cast<void*>(0x20);
}
void* BIONIC_CALL GetJavaClass(void*, void*) { return reinterpret_cast<void*>(0x30); }
void* BIONIC_CALL GetJavaMethod(void*, void*, const char* name, const char*) {
    if (std::strcmp(name, "toString") == 0) return reinterpret_cast<void*>(0x40);
    if (std::strcmp(name, "getCause") == 0) return reinterpret_cast<void*>(0x41);
    if (std::strcmp(name, "doFrame") == 0) return reinterpret_cast<void*>(0x63);
    if (std::strcmp(name, "<init>") == 0) return reinterpret_cast<void*>(0x64);
    return nullptr;
}
void* BIONIC_CALL GetJavaStaticMethod(void*, void*, const char* name, const char*) {
    if (std::strcmp(name, "nanoTime") == 0) return reinterpret_cast<void*>(0x61);
    if (std::strcmp(name, "getInstance") == 0) return reinterpret_cast<void*>(0x62);
    Require(std::strcmp(name, "getStackTraceString") == 0);
    return reinterpret_cast<void*>(0x42);
}
std::int64_t BIONIC_CALL CallJavaStaticLong(void*, void*, void*, const void*) { return 0x1234; }
void* BIONIC_CALL NewJavaObject(void*, void*, void*, const void*) {
    return reinterpret_cast<void*>(0x71);
}
void* BIONIC_CALL NewJavaObjectArray(void*, int, void*, void*) {
    return reinterpret_cast<void*>(0x70);
}
void BIONIC_CALL SetJavaObjectArrayElement(void*, void*, int, void*) {}
void BIONIC_CALL CallJavaVoid(void*, void*, void*, const void*) {}
void* BIONIC_CALL CallJavaObject(void*, void*, void* method, const void*) {
    return method == reinterpret_cast<void*>(0x40) ? reinterpret_cast<void*>(0x50) : nullptr;
}
void* BIONIC_CALL CallJavaStaticObject(void*, void*, void*, const void*) {
    return reinterpret_cast<void*>(0x51);
}
const char* BIONIC_CALL GetJavaStringChars(void*, void* string, unsigned char*) {
    if (string == reinterpret_cast<void*>(0x50))
        return "java.lang.IllegalStateException: FAILED_TRANSACTION";
    if (string == reinterpret_cast<void*>(0x51))
        return "java.lang.IllegalStateException: FAILED_TRANSACTION\n\tat android.view.ViewRootImpl.performTraversals";
    return nullptr;
}
void BIONIC_CALL ReleaseJavaStringChars(void*, void*, const char*) {}

void TestBuildArtBootClassPath() {
    const auto root = std::filesystem::temp_directory_path() /
        (L"winand-art-boot-class-path-" + std::to_wstring(GetCurrentProcessId()));
    std::error_code ignored;
    std::filesystem::remove_all(root, ignored);
    const auto create = [&](std::wstring_view relative) {
        const auto path = root / relative;
        std::filesystem::create_directories(path.parent_path());
        std::ofstream output(path, std::ios::binary);
        output << "test";
        Require(static_cast<bool>(output));
    };
    for (const wchar_t* jar : {L"apex/com.android.art/javalib/core-oj.jar",
                               L"apex/com.android.art/javalib/core-libart.jar",
                               L"apex/com.android.art/javalib/okhttp.jar",
                               L"apex/com.android.art/javalib/bouncycastle.jar",
                               L"apex/com.android.art/javalib/apache-xml.jar",
                               L"apex/com.android.i18n/javalib/core-icu4j.jar"})
        create(jar);
    std::wstring error;
    const auto core = winand::runtime::BuildArtBootClassPath(root, false, error);
    Require(core.has_value() && error.empty());
    Require(core->starts_with("-Xbootclasspath:/apex/com.android.art/javalib/core-oj.jar:"));
    Require(core->find("/apex/com.android.i18n/javalib/core-icu4j.jar") != std::string::npos);

    for (const wchar_t* jar : {L"apex/com.android.conscrypt/javalib/conscrypt.jar",
                               L"framework/framework.jar", L"framework/framework-graphics.jar",
                               L"framework/framework-location.jar", L"framework/ext.jar",
                               L"framework/telephony-common.jar", L"framework/voip-common.jar",
                               L"framework/ims-common.jar",
                               L"framework/framework-ondeviceintelligence-platform.jar"})
        create(jar);
    create(L"apex/com.android.wifi/javalib/framework-wifi.jar");
    const auto framework = winand::runtime::BuildArtBootClassPath(root, true, error);
    Require(framework.has_value() && error.empty());
    Require(framework->find(":/system/framework/framework.jar") != std::string::npos);
    Require(framework->ends_with(":/apex/com.android.wifi/javalib/framework-wifi.jar"));

    std::filesystem::remove(root / L"framework/framework.jar");
    const auto incomplete = winand::runtime::BuildArtBootClassPath(root, true, error);
    Require(!incomplete.has_value() && !error.empty());
    std::filesystem::remove_all(root, ignored);
}

void TestMapArtBootFiles() {
    const auto root = std::filesystem::temp_directory_path() /
        (L"winand-art-boot-files-" + std::to_wstring(GetCurrentProcessId()));
    std::error_code ignored;
    std::filesystem::remove_all(root, ignored);
    const auto directory = root / L"framework/x86_64";
    std::filesystem::create_directories(directory);
    const auto write = [&](const wchar_t* name, std::string_view data) {
        std::ofstream out(directory / name, std::ios::binary);
        out << data;
        Require(static_cast<bool>(out));
    };
    const auto require_rejected = [&] {
        bool rejected = false;
        try {
            (void)winand::runtime::MapArtBootFiles(root);
        } catch (const std::runtime_error&) {
            rejected = true;
        }
        Require(rejected);
    };
    write(L"boot.art", "image");
    write(L"boot.vdex", "dex");
    require_rejected();
    write(L"boot.oat", "");
    require_rejected();
    write(L"boot.oat", "code");
    write(L"boot-framework.oat", "split code");
    write(L"boot-framework.oat.fsv_meta", "metadata");
    write(L"other.art", "unrelated");
    {
        const auto files = winand::runtime::MapArtBootFiles(root);
        Require(files.size() == 4);
        constexpr std::string_view expected[] = {"image", "code", "dex", "split code"};
        for (size_t index = 0; index < files.size(); ++index) {
            const auto bytes = files[index]->bytes();
            Require(std::string_view(bytes.data(), bytes.size()) == expected[index]);
            MEMORY_BASIC_INFORMATION memory{};
            Require(::VirtualQuery(bytes.data(), &memory, sizeof(memory)) == sizeof(memory));
            Require(memory.Type == MEM_MAPPED && memory.Protect == PAGE_READONLY);
        }
    }
    std::filesystem::remove_all(root, ignored);
}

} // namespace

int main(int argc, char** argv) {
    if (argc == 2 && std::string_view(argv[1]) == "--boot-files") {
        TestMapArtBootFiles();
        return 0;
    }
    static_assert(std::is_same_v<winand::runtime::JavaVmSession::DestroyFunction,
                                 int (BIONIC_CALL *)(void*)>);
    Require(winand::runtime::detail::IsOptionalProcessLifecycleFailure(
        L"androidx.emoji2.text.EmojiCompatInitializer",
        L"Running initializer raised: ProcessLifecycleInitializer cannot be initialized lazily."));
    Require(!winand::runtime::detail::IsOptionalProcessLifecycleFailure(
        L"androidx.work.WorkManagerInitializer",
        L"ProcessLifecycleInitializer was not registered."));
    Require(!winand::runtime::detail::IsOptionalProcessLifecycleFailure(
        L"androidx.lifecycle.ProcessLifecycleInitializer",
        L"initializer failed for another reason"));
    Require(winand::runtime::AppDataGuestPath(L"org.example.weather") ==
            L"/data/user/0/org.example.weather");
    TestBuildArtBootClassPath();
    destroyed = 0;
    const auto app_data = std::filesystem::temp_directory_path() /
        (L"winand-app-data-" + std::to_wstring(GetCurrentProcessId()));
    std::error_code cleanup_error;
    std::filesystem::remove_all(app_data, cleanup_error);
    std::wstring app_data_error;
    Require(winand::runtime::PrepareAppDataDirectories(app_data, app_data_error));
    for (const auto* child : {L"files", L"cache", L"code_cache", L"databases",
                              L"no_backup", L"shared_prefs"})
        Require(std::filesystem::is_directory(app_data / child));
    Require(winand::runtime::PrepareAppDataDirectories(app_data, app_data_error));
    std::filesystem::remove_all(app_data, cleanup_error);
    {
        void* old_env_table[256]{};
        void* current_env_table[256]{};
        current_env_table[22] = reinterpret_cast<void*>(DeleteGlobal);
        void** old_env_functions = old_env_table;
        void** current_env_functions = current_env_table;
        void*** old_env = &old_env_functions;
        void*** live_env = &current_env_functions;
        void* vm_table[8]{};
        vm_table[4] = reinterpret_cast<void*>(AttachCurrentThread);
        vm_table[5] = reinterpret_cast<void*>(DetachCurrentThread);
        vm_table[6] = reinterpret_cast<void*>(GetEnv);
        void** vm_functions = vm_table;
        void*** vm = &vm_functions;
        expected_vm = vm;
        current_env = live_env;
        expected_delete_env = live_env;
        deleted_references = 0;
        get_env_status = 0;
        void* android_runtime_vm = nullptr;
        winand::runtime::JavaVmSession session(vm, old_env, Destroy, &android_runtime_vm);
        Require(android_runtime_vm == vm);
        Require(session.vm() == vm);
        Require(session.env() == old_env);
        session.SetActivityObjects(reinterpret_cast<void*>(7), reinterpret_cast<void*>(8));
        Require(destroyed == 0);
        Require(session.Destroy() == 0);
        Require(destroyed == 1);
        Require(android_runtime_vm == nullptr);
        Require(deleted_references == 2);
        Require(session.Destroy() == 0);
        Require(destroyed == 1);
    }
    Require(destroyed == 1);

    {
        void* table[256]{};
        table[6] = reinterpret_cast<void*>(FindDexReporterClass);
        table[113] = reinterpret_cast<void*>(GetDexReporterMethod);
        table[143] = reinterpret_cast<void*>(SetDexReporter);
        table[228] = reinterpret_cast<void*>(HasDexReporterException);
        void** table_pointer = table;
        auto* env = &table_pointer;
        void* vm_table[8]{};
        vm_table[4] = reinterpret_cast<void*>(AttachCurrentThread);
        vm_table[5] = reinterpret_cast<void*>(DetachCurrentThread);
        vm_table[6] = reinterpret_cast<void*>(GetEnv);
        void** vm_functions = vm_table;
        void*** vm = &vm_functions;
        expected_vm = vm;
        current_env = env;
        get_env_status = 0;
        dex_reporter_calls = 0;
        dex_reporter_exception = false;
        winand::runtime::JavaVmSession session(vm, env, Destroy);
        std::wstring error;
        Require(session.DisableDexClassLoaderReporter(error));
        Require(error.empty() && dex_reporter_calls == 1);

        dex_reporter_method = nullptr;
        Require(!session.DisableDexClassLoaderReporter(error));
        Require(error == L"Android's optional dex-load reporter is unavailable.");
        dex_reporter_method = reinterpret_cast<void*>(10);
    }

    {
        void* table[256]{};
        table[31] = reinterpret_cast<void*>(GetObjectClass);
        table[94] = reinterpret_cast<void*>(GetLoadedApkField);
        table[104] = reinterpret_cast<void*>(SetLoadedApkField);
        table[33] = reinterpret_cast<void*>(GetContextMethod);
        table[63] = reinterpret_cast<void*>(CallSetOuterContext);
        table[23] = reinterpret_cast<void*>(DeleteLocal);
        table[228] = reinterpret_cast<void*>(HasDexReporterException);
        void** table_pointer = table;
        auto* env = &table_pointer;
        void* vm_table[8]{};
        vm_table[4] = reinterpret_cast<void*>(AttachCurrentThread);
        vm_table[6] = reinterpret_cast<void*>(GetEnv);
        void** vm_functions = vm_table;
        void*** vm = &vm_functions;
        expected_vm = vm;
        current_env = env;
        get_env_status = 0;
        expected_application_loader = reinterpret_cast<void*>(15);
        loaded_apk_field_writes = 0;
        winand::runtime::JavaVmSession session(vm, env, Destroy);
        std::wstring error;
        Require(session.SetLoadedApkClassLoaders(loaded_apk_object,
            expected_application_loader, expected_application_loader, error));
        Require(error.empty() && loaded_apk_field_writes == 2);
        application_binding_steps = 0;
        Require(session.BindApplication(loaded_apk_object, app_context_object,
                                        application_object, error));
        Require(error.empty() && application_binding_steps == 2);
        application_field_available = false;
        Require(!session.BindApplication(loaded_apk_object, app_context_object,
                                         application_object, error));
        Require(!error.empty() && application_binding_steps == 2);
        application_field_available = true;
        table[6] = reinterpret_cast<void*>(FindBoundClass);
        table[30] = reinterpret_cast<void*>(NewBoundData);
        table[33] = reinterpret_cast<void*>(GetBoundConstructor);
        table[94] = reinterpret_cast<void*>(GetBoundField);
        table[104] = reinterpret_cast<void*>(SetBoundField);
        table[163] = reinterpret_cast<void*>(NewBoundName);
        table[23] = reinterpret_cast<void*>(DeleteBoundLocal);
        table[22] = reinterpret_cast<void*>(DeleteGlobal);
        expected_delete_env = env;
        session.SetActivityObjects(bound_thread_object, nullptr);
        process_binding_steps = 0;
        Require(session.BindProcess(bound_app_info_object, loaded_apk_object,
                                    L"org.breezyweather", error));
        Require(error.empty() && process_binding_steps == 4);
        bound_field_available = false;
        Require(!session.BindProcess(bound_app_info_object, loaded_apk_object,
                                     L"org.breezyweather", error));
        Require(!error.empty() && process_binding_steps == 4);
        bound_field_available = true;
        Require(!session.BindProcess(bound_app_info_object, loaded_apk_object, L"", error));
        Require(!error.empty() && process_binding_steps == 4);
    }

    {
        void* vm_table[8]{};
        vm_table[4] = reinterpret_cast<void*>(AttachCurrentThread);
        vm_table[6] = reinterpret_cast<void*>(GetEnv);
        void** vm_functions = vm_table;
        void*** vm = &vm_functions;
        expected_vm = vm;
        get_env_status = -2;
        attach_status = 0;
        current_env = reinterpret_cast<void*>(4);
        winand::runtime::JavaVmSession session(vm, reinterpret_cast<void*>(3), Destroy);
    }
    Require(destroyed == 4);

    {
        void* env_table[256]{};
        void** env_functions = env_table;
        void*** env = &env_functions;
        void* vm_table[8]{};
        vm_table[4] = reinterpret_cast<void*>(AttachCurrentThread);
        vm_table[6] = reinterpret_cast<void*>(GetEnv);
        void** vm_functions = vm_table;
        void*** vm = &vm_functions;
        expected_vm = vm;
        get_env_status = 0;
        current_env = env;
        destroy_status = -1;
        {
            winand::runtime::JavaVmSession session(vm, env, Destroy);
            Require(session.Destroy() == -1);
            Require(session.Destroy() == -1);
            Require(destroyed == 5);
        }
        Require(destroyed == 5);
        destroy_status = 0;
    }

    {
        void* env_table[256]{};
        void** env_functions = env_table;
        void*** env = &env_functions;
        void* vm_table[8]{};
        vm_table[4] = reinterpret_cast<void*>(AttachCurrentThread);
        vm_table[6] = reinterpret_cast<void*>(GetEnv);
        void** vm_functions = vm_table;
        void*** vm = &vm_functions;
        void* android_runtime_vm = nullptr;
        expected_vm = vm;
        get_env_status = 0;
        current_env = env;
        destroy_status = -1;
        {
            winand::runtime::JavaVmSession session(vm, env, Destroy, &android_runtime_vm);
            Require(android_runtime_vm == vm);
            Require(session.Destroy() == -1);
            Require(android_runtime_vm == nullptr);
        }
        destroy_status = 0;
    }

    {
        void* table[256]{};
        table[21] = reinterpret_cast<void*>(NewGlobal);
        table[22] = reinterpret_cast<void*>(DeleteGlobal);
        table[15] = reinterpret_cast<void*>(GetPendingJavaException);
        table[25] = reinterpret_cast<void*>(NewJavaLocalReference);
        table[6] = reinterpret_cast<void*>(FindJavaClass);
        table[31] = reinterpret_cast<void*>(GetJavaClass);
        table[33] = reinterpret_cast<void*>(GetJavaMethod);
        table[36] = reinterpret_cast<void*>(CallJavaObject);
        table[113] = reinterpret_cast<void*>(GetJavaStaticMethod);
        table[116] = reinterpret_cast<void*>(CallJavaStaticObject);
        table[169] = reinterpret_cast<void*>(GetJavaStringChars);
        table[170] = reinterpret_cast<void*>(ReleaseJavaStringChars);
        table[23] = reinterpret_cast<void*>(DeleteJavaReference);
        table[39] = reinterpret_cast<void*>(SendEmptyMessage);
        table[119] = reinterpret_cast<void*>(LoopOnce);
        table[228] = reinterpret_cast<void*>(HasJavaException);
        table[17] = reinterpret_cast<void*>(ClearJavaException);
        table[63] = reinterpret_cast<void*>(CallJavaVoid);
        table[134] = reinterpret_cast<void*>(CallJavaStaticLong);
        table[30] = reinterpret_cast<void*>(NewJavaObject);
        table[172] = reinterpret_cast<void*>(NewJavaObjectArray);
        table[174] = reinterpret_cast<void*>(SetJavaObjectArrayElement);
        void** table_pointer = table;
        auto* env = &table_pointer;
        void* vm_table[8]{};
        vm_table[4] = reinterpret_cast<void*>(AttachCurrentThread);
        vm_table[5] = reinterpret_cast<void*>(DetachCurrentThread);
        vm_table[6] = reinterpret_cast<void*>(GetEnv);
        void** vm_functions = vm_table;
        void*** vm = &vm_functions;
        expected_vm = vm;
        get_env_status = 0;
        current_env = env;
        expected_delete_env = env;
        winand::runtime::JavaVmSession session(vm, env, Destroy);
        std::wstring pump_error;
        empty_messages = 0;
        loop_dispatches = 0;
        loop_continues = true;
        java_exception = false;
        Require(session.SetMainLooperObjects(reinterpret_cast<void*>(2), reinterpret_cast<void*>(3),
            reinterpret_cast<void*>(4), reinterpret_cast<void*>(6), reinterpret_cast<void*>(5),
            0x1122334455667788LL, 17, reinterpret_cast<void*>(7), reinterpret_cast<void*>(8)));
        std::wstring wake_error;
        get_env_status = 0;
        attach_status = 0;
        detached_threads = 0;
        Require(session.WakeMainLooper(wake_error) && wake_error.empty());
        Require(empty_messages == 1 && detached_threads == 0 && loop_dispatches == 0);
        get_env_status = -2;
        Require(session.WakeMainLooper(wake_error) && wake_error.empty());
        Require(empty_messages == 2 && detached_threads == 1 && loop_dispatches == 0);
        get_env_status = 0;
        Require(session.PumpMainLooper(pump_error) && pump_error.empty());
        Require(empty_messages == 2 && loop_dispatches == 1);
        loop_continues = false;
        Require(!session.PumpMainLooper(pump_error) && pump_error == L"Android's main Looper has quit.");
        Require(empty_messages == 2 && loop_dispatches == 2 && delayed_wakes == 1);
        java_exception = true;
        Require(!session.PumpMainLooper(pump_error));
        Require(!java_exception);
        Require(pump_error.find(L"at android.view.ViewRootImpl.performTraversals") !=
                std::wstring::npos);
    }
}
