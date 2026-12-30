#include <windows.h>
#include "art_vm_startup.h"
#include "art_guest_paths.h"
#include "winand/invoke_published_guest_code.h"
#include "winand/jni_guest_dispatch.h"

#include "encoding.h"
#include "libc/stdlib.h"
#include "libc/tls.h"

#include <cstdio>
#include <charconv>
#include <fstream>
#include <algorithm>
#include <climits>
#include <cstdint>
#include <functional>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace winand::runtime {

namespace {

} // namespace

bool detail::IsOptionalProcessLifecycleFailure(std::wstring_view initializer_name,
                                               std::wstring_view error) noexcept {
    return !initializer_name.empty() &&
           error.find(L"ProcessLifecycleInitializer cannot be initialized lazily") !=
               std::wstring_view::npos;
}

std::vector<std::unique_ptr<winand::PackageFile>> MapArtBootFiles(
    const std::filesystem::path& system) {
    const auto directory = system / L"framework/x86_64";
    std::vector<std::unique_ptr<winand::PackageFile>> files;
    std::vector<WIN32_MEMORY_RANGE_ENTRY> ranges;
    const auto map = [&](const std::filesystem::path& path) {
        auto file = std::make_unique<winand::PackageFile>(path);
        const auto bytes = file->bytes();
        if (bytes.empty())
            throw std::runtime_error("Empty ART boot artifact: " +
                winand::encode_text(path.wstring(), winand::Encoding::Utf8));
        ranges.push_back({const_cast<char*>(bytes.data()), bytes.size()});
        files.push_back(std::move(file));
    };
    for (const auto* name : {L"boot.art", L"boot.oat", L"boot.vdex"})
        map(directory / name);
    for (const auto& entry : std::filesystem::directory_iterator(directory)) {
        const auto& path = entry.path();
        const auto name = path.filename().wstring();
        const auto extension = path.extension();
        if (name.starts_with(L"boot-") &&
            (extension == L".art" || extension == L".oat" || extension == L".vdex") &&
            entry.is_regular_file())
            map(path);
    }
    // Prefetch is advisory. File views are still valid if Windows declines it.
    ::PrefetchVirtualMemory(::GetCurrentProcess(), ranges.size(), ranges.data(), 0);
    return files;
}

bool PrepareAppDataDirectories(const std::filesystem::path& root, std::wstring& error) {
    if (root.empty()) {
        error = L"Android app data directory is empty.";
        return false;
    }
    std::error_code ec;
    std::filesystem::create_directories(root, ec);
    if (ec || !std::filesystem::is_directory(root, ec) || ec) {
        error = L"Cannot create Android app data directory: " + root.wstring();
        return false;
    }
    constexpr std::wstring_view children[] = {
        L"files", L"cache", L"code_cache", L"databases", L"no_backup", L"shared_prefs"
    };
    for (const auto child : children) {
        ec.clear();
        const auto directory = root / child;
        std::filesystem::create_directories(directory, ec);
        if (ec || !std::filesystem::is_directory(directory, ec) || ec) {
            error = L"Cannot create Android app data subdirectory: " + directory.wstring();
            return false;
        }
    }
    error.clear();
    return true;
}

std::wstring AppDataGuestPath(std::wstring_view package_id) {
    return std::wstring(L"/data/user/0/") + std::wstring(package_id);
}

namespace {

struct JavaVmOption {
    char* option;
    void* extra;
};

struct JavaVmArguments {
    int version;
    int count;
    JavaVmOption* options;
    unsigned char ignore_unrecognized;
};

struct JValue {
    union {
        void* l = nullptr;
        unsigned char z;
        int i;
        std::int64_t j;
    } value;
};

std::wstring TakeJavaException(void* env);

static_assert(sizeof(JValue) == sizeof(void*));
static_assert(JValue{}.value.l == nullptr);

static_assert(sizeof(JavaVmOption) == 16 && sizeof(JavaVmArguments) == 24);

std::wstring SetHwuiIsolatedProcess(void* env) {
    const auto* table = *static_cast<void***>(env);
    using FindClass = void* (BIONIC_CALL *)(void*, const char*);
    using GetStaticMethod = void* (BIONIC_CALL *)(void*, void*, const char*, const char*);
    using CallStaticVoid = void (BIONIC_CALL *)(void*, void*, void*, const void*);
    using DeleteLocalRef = void (BIONIC_CALL *)(void*, void*);
    using ExceptionCheck = unsigned char (BIONIC_CALL *)(void*);
    auto* clazz = winand::guest::MakeGuestJniFunction<FindClass>(table, 6)(
        env, "android/graphics/HardwareRenderer");
    const auto exception_check = winand::guest::MakeGuestJniFunction<ExceptionCheck>(table, 228);
    if (!clazz || exception_check(env)) {
        const auto detail = TakeJavaException(env);
        return detail.empty()
            ? L"Android HardwareRenderer is unavailable for isolated GPU setup."
            : L"Android HardwareRenderer lookup failed: " + detail + L".";
    }
    auto* method = winand::guest::MakeGuestJniFunction<GetStaticMethod>(table, 113)(
        env, clazz, "nSetIsolatedProcess", "(Z)V");
    if (!method || exception_check(env)) {
        const auto detail = TakeJavaException(env);
        winand::guest::MakeGuestJniFunction<DeleteLocalRef>(table, 23)(env, clazz);
        return detail.empty()
            ? L"Android HardwareRenderer has no nSetIsolatedProcess entry point."
            : L"Android HardwareRenderer isolated-process lookup failed: " + detail + L".";
    }
    JValue argument{};
    argument.value.z = 1;
    winand::guest::MakeGuestJniFunction<CallStaticVoid>(table, 143)(env, clazz, method, &argument);
    const bool failed = exception_check(env) != 0;
    const auto detail = failed ? TakeJavaException(env) : std::wstring{};
    winand::guest::MakeGuestJniFunction<DeleteLocalRef>(table, 23)(env, clazz);
    if (failed) {
        return detail.empty()
            ? L"Android could not configure HWUI for an isolated host display."
            : L"Android HWUI isolated-process setup failed: " + detail + L".";
    }
    return {};
}


std::wstring TakeJavaException(void* env) {
    const auto* table = *static_cast<void***>(env);
    using GetException = void* (BIONIC_CALL *)(void*);
    using Clear = void (BIONIC_CALL *)(void*);
    using GetClass = void* (BIONIC_CALL *)(void*, void*);
    using GetMethod = void* (BIONIC_CALL *)(void*, void*, const char*, const char*);
    using CallObject = void* (BIONIC_CALL *)(void*, void*, void*, const void*);
    using GetChars = const char* (BIONIC_CALL *)(void*, void*, unsigned char*);
    using ReleaseChars = void (BIONIC_CALL *)(void*, void*, const char*);
    using DeleteRef = void (BIONIC_CALL *)(void*, void*);
    using NewLocalRef = void* (BIONIC_CALL *)(void*, void*);
    using FindClass = void* (BIONIC_CALL *)(void*, const char*);
    using GetStaticMethod = void* (BIONIC_CALL *)(void*, void*, const char*, const char*);
    using CallStaticObject = void* (BIONIC_CALL *)(void*, void*, void*, const void*);
    using ExceptionCheck = unsigned char (BIONIC_CALL *)(void*);
    const auto clear = winand::guest::MakeGuestJniFunction<Clear>(table, 17);
    const auto delete_ref = winand::guest::MakeGuestJniFunction<DeleteRef>(table, 23);
    auto* exception = winand::guest::MakeGuestJniFunction<GetException>(table, 15)(env);
    clear(env);
    if (!exception) return {};
    auto* diagnostic_exception = winand::guest::MakeGuestJniFunction<NewLocalRef>(table, 25)(env, exception);
    clear(env);

    const auto call = winand::guest::MakeGuestJniFunction<CallObject>(table, 36);
    const auto get_method = winand::guest::MakeGuestJniFunction<GetMethod>(table, 33);
    std::wstring detail;
    // Bound the walk in case a throwable has a cyclic cause chain.
    for (unsigned depth = 0; exception && depth < 8; ++depth) {
        auto* type = winand::guest::MakeGuestJniFunction<GetClass>(table, 31)(env, exception);
        auto* to_string = type ? get_method(env, type, "toString", "()Ljava/lang/String;") : nullptr;
        auto* text = to_string ? call(env, exception, to_string, nullptr) : nullptr;
        const auto* chars = text ? winand::guest::MakeGuestJniFunction<GetChars>(table, 169)(env, text, nullptr) : nullptr;
        if (chars) {
            if (!detail.empty()) detail += L"; caused by ";
            detail += winand::decode_text(chars);
            winand::guest::MakeGuestJniFunction<ReleaseChars>(table, 170)(env, text, chars);
        }
        clear(env);
        if (text) delete_ref(env, text);
        auto* get_cause = type ? get_method(env, type, "getCause", "()Ljava/lang/Throwable;") : nullptr;
        auto* cause = get_cause ? call(env, exception, get_cause, nullptr) : nullptr;
        clear(env);
        if (type) delete_ref(env, type);
        delete_ref(env, exception);
        exception = cause;
    }
    if (exception) delete_ref(env, exception);

    if (diagnostic_exception) {
        const auto find_class = winand::guest::MakeGuestJniFunction<FindClass>(table, 6);
        const auto get_static_method = winand::guest::MakeGuestJniFunction<GetStaticMethod>(table, 113);
        const auto call_static_object = winand::guest::MakeGuestJniFunction<CallStaticObject>(table, 116);
        const auto exception_check = winand::guest::MakeGuestJniFunction<ExceptionCheck>(table, 228);
        auto* log_class = find_class(env, "android/util/Log");
        auto* get_stack_trace = log_class
            ? get_static_method(env, log_class, "getStackTraceString",
                "(Ljava/lang/Throwable;)Ljava/lang/String;") : nullptr;
        if (exception_check(env)) clear(env);
        if (get_stack_trace) {
            JValue arguments[1]{};
            arguments[0].value.l = diagnostic_exception;
            auto* stack_text = call_static_object(env, log_class, get_stack_trace, arguments);
            if (stack_text && !exception_check(env)) {
                const auto* chars = winand::guest::MakeGuestJniFunction<GetChars>(table, 169)(
                    env, stack_text, nullptr);
                if (chars) {
                    const auto stack = winand::decode_text(chars);
                    winand::guest::MakeGuestJniFunction<ReleaseChars>(table, 170)(
                        env, stack_text, chars);
                    if (!stack.empty()) {
                        if (!detail.empty()) detail.push_back(L'\n');
                        detail.append(stack);
                    }
                }
            }
            if (stack_text) delete_ref(env, stack_text);
        }
        if (exception_check(env)) clear(env);
        if (log_class) delete_ref(env, log_class);
        delete_ref(env, diagnostic_exception);
    }
    return detail;
}

std::wstring InitializeApplicationSharedMemory(JavaVmSession& session) {
    void* env = session.env();
    const auto* table = *static_cast<void***>(env);
    using FindClass = void* (BIONIC_CALL *)(void*, const char*);
    using GetStaticMethod = void* (BIONIC_CALL *)(void*, void*, const char*, const char*);
    using CallStaticObject = void* (BIONIC_CALL *)(void*, void*, void*, const void*);
    using CallStaticVoid = void (BIONIC_CALL *)(void*, void*, void*, const void*);
    using ExceptionCheck = unsigned char (BIONIC_CALL *)(void*);

    auto* shared_memory = winand::guest::MakeGuestJniFunction<FindClass>(table, 6)(
        env, "com/android/internal/os/ApplicationSharedMemory");
    auto* create = shared_memory
        ? winand::guest::MakeGuestJniFunction<GetStaticMethod>(table, 113)(
            env, shared_memory, "create",
            "()Lcom/android/internal/os/ApplicationSharedMemory;")
        : nullptr;
    if (!create || winand::guest::MakeGuestJniFunction<ExceptionCheck>(table, 228)(env)) {
        const auto detail = TakeJavaException(env);
        return detail.empty() ? L" Android ApplicationSharedMemory initializer is unavailable."
                              : L" Android ApplicationSharedMemory creation failed: " + detail + L".";
    }

    auto* instance = winand::guest::MakeGuestJniFunction<CallStaticObject>(table, 116)(
        env, shared_memory, create, nullptr);
    if (winand::guest::MakeGuestJniFunction<ExceptionCheck>(table, 228)(env) || !instance) {
        const auto detail = TakeJavaException(env);
        return detail.empty() ? L" Android ApplicationSharedMemory creation returned null."
                              : L" Android ApplicationSharedMemory creation failed: " + detail + L".";
    }

    auto* set_instance = winand::guest::MakeGuestJniFunction<GetStaticMethod>(table, 113)(
        env, shared_memory, "setInstance",
        "(Lcom/android/internal/os/ApplicationSharedMemory;)V");
    if (!set_instance) {
        const auto detail = TakeJavaException(env);
        return detail.empty() ? L" Android ApplicationSharedMemory setter is unavailable."
                              : L" Android ApplicationSharedMemory setup failed: " + detail + L".";
    }
    JValue arguments[1]{};
    arguments[0].value.l = instance;
    winand::guest::MakeGuestJniFunction<CallStaticVoid>(table, 143)(env, shared_memory, set_instance, arguments);
    if (winand::guest::MakeGuestJniFunction<ExceptionCheck>(table, 228)(env)) {
        const auto detail = TakeJavaException(env);
        return detail.empty() ? L" Android ApplicationSharedMemory setup raised a Java exception."
                              : L" Android ApplicationSharedMemory setup failed: " + detail + L".";
    }
    return {};
}

std::wstring InitializeMainThread(JavaVmSession& session, bool& system_context_created) {
    char jit_trace_value[2]{};
    const bool trace_jit = ::GetEnvironmentVariableA("WINAND_ART_VERBOSE_JIT", jit_trace_value,
        static_cast<DWORD>(std::size(jit_trace_value))) == 1 && jit_trace_value[0] == '1';
    const auto trace_phase = [&](const char* phase) {
        if (trace_jit) {
            std::fprintf(stderr, "[WinAnd ART] InitializeMainThread %s\n", phase);
            std::fflush(stderr);
        }
    };
    trace_phase("begin");
    void* env = session.env();
    system_context_created = false;
    const auto* table = *static_cast<void***>(env);
    using FindClass = void* (BIONIC_CALL *)(void*, const char*);
    using GetMethod = void* (BIONIC_CALL *)(void*, void*, const char*, const char*);
    using GetStaticMethod = void* (BIONIC_CALL *)(void*, void*, const char*, const char*);
    using CallVoid = void (BIONIC_CALL *)(void*, void*, void*, const void*);
    using CallObject = void* (BIONIC_CALL *)(void*, void*, void*, const void*);
    using IsSameObject = unsigned char (BIONIC_CALL *)(void*, void*, void*);
    using ExceptionCheck = unsigned char (BIONIC_CALL *)(void*);
    using ExceptionAction = void (BIONIC_CALL *)(void*);
    const auto get_static_method = winand::guest::MakeGuestJniFunction<GetStaticMethod>(table, 113);
    const auto has_exception = winand::guest::MakeGuestJniFunction<ExceptionCheck>(table, 228);
    auto* looper = winand::guest::MakeGuestJniFunction<FindClass>(table, 6)(env, "android/os/Looper");
    trace_phase("Looper class");
    auto* prepare = looper ? get_static_method(env, looper, "prepareMainLooper", "()V") : nullptr;
    if (prepare) winand::guest::MakeGuestJniFunction<CallVoid>(table, 143)(env, looper, prepare, nullptr);
    trace_phase("prepareMainLooper");

    constexpr auto signature = "()Landroid/os/Looper;";
    auto* get_main = prepare && !has_exception(env)
        ? get_static_method(env, looper, "getMainLooper", signature) : nullptr;
    auto* get_current = get_main ? get_static_method(env, looper, "myLooper", signature) : nullptr;
    const auto call = winand::guest::MakeGuestJniFunction<CallObject>(table, 116);
    auto* main = get_current ? call(env, looper, get_main, nullptr) : nullptr;
    auto* current = main && !has_exception(env) ? call(env, looper, get_current, nullptr) : nullptr;
    trace_phase("getMainLooper and myLooper");
    if (has_exception(env)) {
        winand::guest::MakeGuestJniFunction<ExceptionAction>(table, 16)(env);
        winand::guest::MakeGuestJniFunction<ExceptionAction>(table, 17)(env);
        return L" Android main Looper initialization raised a Java exception.";
    }
    if (!current || !winand::guest::MakeGuestJniFunction<IsSameObject>(table, 24)(env, main, current))
        return L" Android main Looper is unavailable on the launch thread.";
    auto* looper_class = looper;
    auto* handler_class = winand::guest::MakeGuestJniFunction<FindClass>(table, 6)(env, "android/os/Handler");
    // A host wake must be deliverable even while a traversal barrier is active.
    auto* create_async = handler_class ? get_static_method(env, handler_class,
        "createAsync", "(Landroid/os/Looper;)Landroid/os/Handler;") : nullptr;
    JValue handler_arguments[1]{};
    handler_arguments[0].value.l = main;
    auto* handler = create_async
        ? call(env, handler_class, create_async, handler_arguments) : nullptr;
    trace_phase("Handler constructed");
    auto* enqueue = handler_class && handler
        ? winand::guest::MakeGuestJniFunction<GetMethod>(table, 33)(env, handler_class, "sendEmptyMessage", "(I)Z") : nullptr;
    auto* delayed = enqueue ? winand::guest::MakeGuestJniFunction<GetMethod>(table, 33)(
        env, handler_class, "sendEmptyMessageDelayed", "(IJ)Z") : nullptr;
    auto* pending = delayed ? winand::guest::MakeGuestJniFunction<GetMethod>(table, 33)(
        env, handler_class, "hasMessages", "(I)Z") : nullptr;
    auto* dispatch = looper_class
        ? winand::guest::MakeGuestJniFunction<GetStaticMethod>(table, 113)(env, looper_class, "loopOnce",
            "(Landroid/os/Looper;JI)Z") : nullptr;
    auto* threshold = looper_class
        ? winand::guest::MakeGuestJniFunction<GetStaticMethod>(table, 113)(env, looper_class, "getThresholdOverride", "()I") : nullptr;
    auto* binder_class = winand::guest::MakeGuestJniFunction<FindClass>(table, 6)(env, "android/os/Binder");
    auto* clear_identity = binder_class
        ? winand::guest::MakeGuestJniFunction<GetStaticMethod>(table, 113)(env, binder_class,
            "clearCallingIdentity", "()J") : nullptr;
    if (!handler || !enqueue || !pending || !dispatch || !threshold || !clear_identity || has_exception(env)) {
        winand::guest::MakeGuestJniFunction<ExceptionAction>(table, 17)(env);
        return L" Android main Looper cannot be integrated with the Windows message pump.";
    }
    using CallStaticLong = std::int64_t (BIONIC_CALL *)(void*, void*, void*, const void*);
    using CallStaticInt = int (BIONIC_CALL *)(void*, void*, void*, const void*);
    const auto call_static_long = winand::guest::MakeGuestJniFunction<CallStaticLong>(table, 134);
    call_static_long(env, binder_class, clear_identity, nullptr);
    const auto identity = call_static_long(env, binder_class, clear_identity, nullptr);
    const auto threshold_override = winand::guest::MakeGuestJniFunction<CallStaticInt>(table, 131)(
        env, looper_class, threshold, nullptr);
    trace_phase("Looper and Binder setup");
    if (has_exception(env) || !session.SetMainLooperObjects(
            main, handler, looper_class, dispatch, enqueue, identity, threshold_override, delayed, pending)) {
        winand::guest::MakeGuestJniFunction<ExceptionAction>(table, 17)(env);
        return L" Android main Looper integration state could not be retained.";
    }
    std::wstring result = L" Android main Looper prepared on the launch thread.";
    if (auto error = InitializeApplicationSharedMemory(session); !error.empty())
        return result + error;
    trace_phase("ApplicationSharedMemory");
    using NewObject = void* (BIONIC_CALL *)(void*, void*, void*, const void*);
    const auto find_class = winand::guest::MakeGuestJniFunction<FindClass>(table, 6);
    const auto get_instance_method = winand::guest::MakeGuestJniFunction<GetMethod>(table, 33);
    auto* activity_thread = find_class(env, "android/app/ActivityThread");
    trace_phase("ActivityThread class lookup");
    auto* constructor = activity_thread ? get_instance_method(env, activity_thread, "<init>", "()V") : nullptr;
    trace_phase("ActivityThread constructor lookup");
    auto* instance = constructor
        ? winand::guest::MakeGuestJniFunction<NewObject>(table, 30)(env, activity_thread, constructor, nullptr) : nullptr;
    trace_phase("ActivityThread constructed");
    if (has_exception(env)) {
        winand::guest::MakeGuestJniFunction<ExceptionAction>(table, 16)(env);
        winand::guest::MakeGuestJniFunction<ExceptionAction>(table, 17)(env);
        return result + L" ActivityThread construction raised a Java exception.";
    }
    if (!instance) return result + L" ActivityThread construction failed.";
    using GetStaticField = void* (BIONIC_CALL *)(void*, void*, const char*, const char*);
    using SetStaticObject = void (BIONIC_CALL *)(void*, void*, void*, void*);
    auto* current_thread_field = winand::guest::MakeGuestJniFunction<GetStaticField>(table, 144)(
        env, activity_thread, "sCurrentActivityThread", "Landroid/app/ActivityThread;");
    trace_phase("ActivityThread current-thread field lookup");
    if (!current_thread_field || has_exception(env)) {
        if (has_exception(env)) winand::guest::MakeGuestJniFunction<ExceptionAction>(table, 17)(env);
        return result + L" ActivityThread current-thread field is unavailable.";
    }
    winand::guest::MakeGuestJniFunction<SetStaticObject>(table, 154)(env, activity_thread, current_thread_field, instance);
    trace_phase("ActivityThread current-thread registration");
    if (has_exception(env)) {
        winand::guest::MakeGuestJniFunction<ExceptionAction>(table, 17)(env);
        return result + L" ActivityThread current-thread registration failed.";
    }
    result += L" ActivityThread constructed.";
    auto* get_context = get_instance_method(env, activity_thread, "getSystemContext", "()Landroid/app/ContextImpl;");
    trace_phase("system ContextImpl method lookup");
    auto* context = get_context
        ? winand::guest::MakeGuestJniFunction<CallObject>(table, 36)(env, instance, get_context, nullptr) : nullptr;
    trace_phase("system ContextImpl lookup");
    if (has_exception(env)) {
        const auto detail = TakeJavaException(env);
        result += detail.empty() ? L" System context creation raised a Java exception."
                                 : L" System context creation failed: " + detail + L".";
        return result;
    }
    if (!context) return result + L" Android system context unavailable.";
    auto* retained_thread = session.NewGlobalReference(instance);
    auto* retained_context = session.NewGlobalReference(context);
    if (!retained_thread || !retained_context) {
        session.DeleteGlobalReference(retained_thread);
        session.DeleteGlobalReference(retained_context);
        return result + L" Android system context could not be retained.";
    }
    session.SetActivityObjects(retained_thread, retained_context);
    system_context_created = true;
    return result + (system_context_created ? L" Android system ContextImpl created."
                                             : L" Android system context unavailable.");
}

std::wstring GuestPath(const std::filesystem::path& path) {
    std::filesystem::path data_root;
    DWORD required = ::GetEnvironmentVariableW(L"WINAND_DATA", nullptr, 0);
    if (required && required <= 32768) {
        std::wstring value(required, L'\0');
        const DWORD length = ::GetEnvironmentVariableW(L"WINAND_DATA", value.data(), required);
        if (length && length < required) {
            value.resize(length);
            data_root = value;
        }
    }
    if (data_root.empty()) {
        required = ::GetEnvironmentVariableW(L"LOCALAPPDATA", nullptr, 0);
        if (required && required <= 32768) {
            std::wstring value(required, L'\0');
            const DWORD length = ::GetEnvironmentVariableW(L"LOCALAPPDATA", value.data(), required);
            if (length && length < required) {
                value.resize(length);
                data_root = std::filesystem::path(value) / L"WinAnd" / L"data";
            }
        }
    }
    const auto guest = HostPathToGuestPath(path, data_root);
    if (!guest) throw std::runtime_error("APK staging path is not on a mounted Windows drive or WinAnd data root");
    return *guest;
}

std::wstring InitializeSystemTypefaces(void* env) {
    const auto* table = *static_cast<void***>(env);
    using FindClass = void* (BIONIC_CALL *)(void*, const char*);
    using GetStaticMethod = void* (BIONIC_CALL *)(void*, void*, const char*, const char*);
    using CallStaticVoid = void (BIONIC_CALL *)(void*, void*, void*, const void*);
    using ExceptionCheck = unsigned char (BIONIC_CALL *)(void*);

    auto* typeface = winand::guest::MakeGuestJniFunction<FindClass>(table, 6)(env, "android/graphics/Typeface");
    auto* initialize = typeface
        ? winand::guest::MakeGuestJniFunction<GetStaticMethod>(table, 113)(
            env, typeface, "loadPreinstalledSystemFontMap", "()V")
        : nullptr;
    if (!initialize || winand::guest::MakeGuestJniFunction<ExceptionCheck>(table, 228)(env)) {
        const auto detail = TakeJavaException(env);
        return detail.empty() ? L" Android system Typeface initializer is unavailable."
                              : L" Android system Typeface initialization failed: " + detail + L".";
    }
    winand::guest::MakeGuestJniFunction<CallStaticVoid>(table, 143)(env, typeface, initialize, nullptr);
    if (winand::guest::MakeGuestJniFunction<ExceptionCheck>(table, 228)(env)) {
        const auto detail = TakeJavaException(env);
        return detail.empty() ? L" Android system Typeface initialization raised a Java exception."
                              : L" Android system Typeface initialization failed: " + detail + L".";
    }
    return {};
}

std::wstring InitializeSystemTypefacesOnAttachedThread(JavaVmSession& session) {
    const winand::GuestFsScope fs;
    const winand::GuestGsTranslationScope gs;
    if (!fs.active())
        return L"Android Typeface worker could not install guest FS TLS.";
    void* vm = session.vm();
    if (!vm) return L"Android Typeface worker has no JavaVM.";
    const auto* vm_table = *static_cast<void***>(vm);
    using GetEnv = int (BIONIC_CALL *)(void*, void**, int);
    using AttachCurrentThread = int (BIONIC_CALL *)(void*, void**, void*);
    using DetachCurrentThread = int (BIONIC_CALL *)(void*);
    constexpr int jni_version_1_6 = 0x00010006;
    constexpr int jni_e_detached = -2;
    void* env = nullptr;
    const int env_status = winand::guest::MakeGuestJniFunction<GetEnv>(vm_table, 6)(vm, &env, jni_version_1_6);
    bool attached_here = false;
    if (env_status == jni_e_detached) {
        const int attach_status = winand::guest::MakeGuestJniFunction<AttachCurrentThread>(vm_table, 4)(
            vm, &env, nullptr);
        if (attach_status != 0 || !env)
            return L"Android Typeface worker could not attach to the JavaVM.";
        attached_here = true;
    } else if (env_status != 0 || !env) {
        return L"Android Typeface worker could not obtain its JNIEnv.";
    }
    std::wstring result;
    try {
            result = InitializeSystemTypefaces(env);
    } catch (const std::exception& failure) {
        result = L"Android Typeface initialization failed: " +
            winand::decode_text(failure.what()) + L".";
    } catch (...) {
        result = L"Android Typeface initialization failed.";
    }
    if (attached_here &&
        winand::guest::MakeGuestJniFunction<DetachCurrentThread>(vm_table, 5)(vm) != 0)
        return L"Android Typeface worker could not detach from the JavaVM.";
    return result;
}

std::wstring LoadLauncherClass(JavaVmSession& session, const AppStartup& app, bool& loaded) {
    loaded = false;
    if (app.apk_files.empty() || app.package_id.empty() || app.launcher_activity.empty())
        return L" APK launcher metadata or APK files are unavailable.";
    if (app.apk_files.size() > 64)
        return L" Too many APK splits were supplied for class loading.";
    auto phase_start = ::GetTickCount64();
    const auto log_phase = [&](const char* phase) {
        const auto now = ::GetTickCount64();
        std::fprintf(stderr, "[WinAnd ART] %s: %llu ms\n", phase,
            static_cast<unsigned long long>(now - phase_start));
        phase_start = now;
    };
    std::wstring dex_path;
    for (const auto& apk : app.apk_files) {
        if (!dex_path.empty()) dex_path += L':';
        dex_path += GuestPath(apk);
    }
    const auto optimized = GuestPath(app.optimized_directory);
    const auto native_libraries = GuestPath(app.native_library_directory);
    if (dex_path.size() > 32768 || optimized.size() > 32768 || native_libraries.size() > 32768)
        return L" APK class-loader paths exceed the runtime limit.";

    void* env = session.env();
    auto** table = *static_cast<void***>(env);
    using FindClass = void* (BIONIC_CALL *)(void*, const char*);
    using GetMethod = void* (BIONIC_CALL *)(void*, void*, const char*, const char*);
    using GetStaticMethod = void* (BIONIC_CALL *)(void*, void*, const char*, const char*);
    using NewObjectA = void* (BIONIC_CALL *)(void*, void*, void*, const JValue*);
    using CallObjectA = void* (BIONIC_CALL *)(void*, void*, void*, const JValue*);
    using CallStaticObjectA = void* (BIONIC_CALL *)(void*, void*, void*, const JValue*);
    using CallStaticBoolean = unsigned char (BIONIC_CALL *)(void*, void*, void*, const JValue*);
    using CallStaticVoid = void (BIONIC_CALL *)(void*, void*, void*, const JValue*);
    using NewString = void* (BIONIC_CALL *)(void*, const std::uint16_t*, int);
    using DeleteLocal = void (BIONIC_CALL *)(void*, void*);
    using ExceptionCheck = unsigned char (BIONIC_CALL *)(void*);
    using ExceptionClear = void (BIONIC_CALL *)(void*);
    const auto find_class = winand::guest::MakeGuestJniFunction<FindClass>(table, 6);
    const auto get_method = winand::guest::MakeGuestJniFunction<GetMethod>(table, 33);
    const auto get_static_method = winand::guest::MakeGuestJniFunction<GetStaticMethod>(table, 113);
    const auto new_object = winand::guest::MakeGuestJniFunction<NewObjectA>(table, 30);
    const auto call_object = winand::guest::MakeGuestJniFunction<CallObjectA>(table, 36);
    const auto call_static_object = winand::guest::MakeGuestJniFunction<CallStaticObjectA>(table, 116);
    const auto call_static_boolean = winand::guest::MakeGuestJniFunction<CallStaticBoolean>(table, 119);
    const auto call_static_void = winand::guest::MakeGuestJniFunction<CallStaticVoid>(table, 143);
    const auto new_string = winand::guest::MakeGuestJniFunction<NewString>(table, 163);
    const auto delete_local = winand::guest::MakeGuestJniFunction<DeleteLocal>(table, 23);
    const auto exception_check = winand::guest::MakeGuestJniFunction<ExceptionCheck>(table, 228);
    const auto exception_clear = winand::guest::MakeGuestJniFunction<ExceptionClear>(table, 17);
    struct LocalReferences {
        void* env;
        winand::guest::GuestJniFunction<DeleteLocal> destroy;
        std::vector<void*> references;
        ~LocalReferences() {
            try {
                    for (auto* reference : references)
                        if (reference) destroy(env, reference);
            } catch (...) {
            }
        }
        void* Keep(void* reference) {
            if (reference) references.push_back(reference);
            return reference;
        }
    } refs{env, delete_local, {}};
    const auto failed = [&](std::wstring_view stage) {
        if (!exception_check(env)) return std::wstring{};
        const auto detail = TakeJavaException(env);
        return std::wstring(L" ") + std::wstring(stage) + L" raised a Java exception" +
            (detail.empty() ? L"." : L": " + detail + L".");
    };
    const auto make_string = [&](std::wstring_view value) -> void* {
        if (value.size() > static_cast<size_t>(INT_MAX)) return nullptr;
        return refs.Keep(new_string(env, reinterpret_cast<const std::uint16_t*>(value.data()),
                                    static_cast<int>(value.size())));
    };

    auto* features_cache_class = refs.Keep(find_class(env, "android/content/pm/SystemFeaturesCache"));
    if (auto error = failed(L"Finding SystemFeaturesCache"); !error.empty()) return error;
    auto* has_features_cache = features_cache_class
        ? get_static_method(env, features_cache_class, "hasInstance", "()Z") : nullptr;
    if (!has_features_cache || exception_check(env)) {
        const auto detail = failed(L"Finding SystemFeaturesCache.hasInstance");
        return detail.empty() ? L" SystemFeaturesCache.hasInstance is unavailable." : detail;
    }
    if (!call_static_boolean(env, features_cache_class, has_features_cache, nullptr)) {
        auto* array_map_class = refs.Keep(find_class(env, "android/util/ArrayMap"));
        auto* cache_constructor = features_cache_class
            ? get_method(env, features_cache_class, "<init>", "(Landroid/util/ArrayMap;)V") : nullptr;
        auto* map_constructor = array_map_class
            ? get_method(env, array_map_class, "<init>", "()V") : nullptr;
        auto* empty_features = map_constructor
            ? refs.Keep(new_object(env, array_map_class, map_constructor, nullptr)) : nullptr;
        JValue cache_arguments[1]{};
        cache_arguments[0].value.l = empty_features;
        auto* cache = cache_constructor && empty_features
            ? refs.Keep(new_object(env, features_cache_class, cache_constructor, cache_arguments)) : nullptr;
        auto* set_features_cache = features_cache_class
            ? get_static_method(env, features_cache_class, "setInstance",
                "(Landroid/content/pm/SystemFeaturesCache;)V") : nullptr;
        if (auto error = failed(L"Constructing the empty SystemFeaturesCache"); !error.empty())
            return error;
        if (!cache || !set_features_cache)
            return L" Could not construct Android's empty SystemFeaturesCache.";
        JValue cache_instance[1]{};
        cache_instance[0].value.l = cache;
        call_static_void(env, features_cache_class, set_features_cache, cache_instance);
        if (auto error = failed(L"Installing SystemFeaturesCache"); !error.empty()) return error;
    }

    std::wstring reporter_error;
    if (!session.DisableDexClassLoaderReporter(reporter_error))
        return L" Disabling Android's optional dex-load reporter failed: " + reporter_error;

    auto* class_loader_class = refs.Keep(find_class(env, "java/lang/ClassLoader"));
    if (auto error = failed(L"Finding ClassLoader"); !error.empty()) return error;
    auto* system_loader_method = class_loader_class
        ? get_static_method(env, class_loader_class, "getSystemClassLoader", "()Ljava/lang/ClassLoader;")
        : nullptr;
    if (!system_loader_method || exception_check(env)) {
        const auto detail = failed(L"Finding ClassLoader.getSystemClassLoader");
        return detail.empty() ? L" ClassLoader.getSystemClassLoader is unavailable." : detail;
    }
    auto* parent = refs.Keep(call_static_object(env, class_loader_class, system_loader_method, nullptr));
    if (auto error = failed(L"Getting the system ClassLoader"); !error.empty()) return error;
    if (!parent) return L" The system ClassLoader is unavailable.";

    auto* dex_loader_class = refs.Keep(find_class(env, "dalvik/system/DexClassLoader"));
    if (auto error = failed(L"Finding DexClassLoader"); !error.empty()) return error;
    auto* dex_constructor = dex_loader_class ? get_method(env, dex_loader_class, "<init>",
        "(Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;Ljava/lang/ClassLoader;)V") : nullptr;
    if (!dex_constructor || exception_check(env)) {
        const auto detail = failed(L"Finding the DexClassLoader constructor");
        return detail.empty() ? L" The DexClassLoader constructor is unavailable." : detail;
    }
    JValue dex_arguments[4]{};
    dex_arguments[0].value.l = make_string(dex_path);
    dex_arguments[1].value.l = make_string(optimized);
    dex_arguments[2].value.l = make_string(native_libraries);
    dex_arguments[3].value.l = parent;
    if (!dex_arguments[0].value.l || !dex_arguments[1].value.l || !dex_arguments[2].value.l)
        return L" Cannot create Java strings for APK class loading.";
    auto* app_loader = refs.Keep(new_object(env, dex_loader_class, dex_constructor, dex_arguments));
    if (auto error = failed(L"Creating the APK DexClassLoader"); !error.empty()) return error;
    if (!app_loader) return L" APK DexClassLoader construction failed.";
    log_phase("APK class loader setup");

    auto* class_name = make_string(app.launcher_activity);
    if (!class_name) return L" Cannot create the launcher Activity class name.";

    auto* instrumentation_class = refs.Keep(find_class(env, "android/app/Instrumentation"));
    auto* instrumentation_constructor = instrumentation_class
        ? get_method(env, instrumentation_class, "<init>", "()V") : nullptr;
    auto* instrumentation = instrumentation_constructor
        ? refs.Keep(new_object(env, instrumentation_class, instrumentation_constructor, nullptr)) : nullptr;
    if (auto error = failed(L"Creating Instrumentation"); !error.empty()) return error;
    if (!instrumentation) return L" Instrumentation construction failed.";

    // ActivityThread's normal bindApplication path calls basicInit() before it
    // uses Instrumentation for lifecycle dispatch. This startup path creates
    // ActivityThread directly, so establish the same relationship explicitly.
    auto* initialize_instrumentation = get_method(env, instrumentation_class, "basicInit",
        "(Landroid/app/ActivityThread;)V");
    if (!initialize_instrumentation)
        return L" Instrumentation.basicInit(ActivityThread) is unavailable.";
    JValue instrumentation_init_arguments[1]{};
    instrumentation_init_arguments[0].value.l = session.activity_thread();
    winand::guest::MakeGuestJniFunction<void (BIONIC_CALL *)(void*, void*, void*, const void*)>(table, 63)(
        env, instrumentation, initialize_instrumentation, instrumentation_init_arguments);
    if (auto error = failed(L"Initializing Instrumentation"); !error.empty()) return error;

    auto* app_info_class = refs.Keep(find_class(env, "android/content/pm/ApplicationInfo"));
    auto* app_info_constructor = app_info_class ? get_method(env, app_info_class, "<init>", "()V") : nullptr;
    auto* app_info = app_info_constructor
        ? refs.Keep(new_object(env, app_info_class, app_info_constructor, nullptr)) : nullptr;
    if (auto error = failed(L"Creating ApplicationInfo"); !error.empty()) return error;
    if (!app_info) return L" ApplicationInfo construction failed.";

    const auto set_object_field = winand::guest::MakeGuestJniFunction<void (BIONIC_CALL *)(void*, void*, void*, void*)>(table, 104);
    const auto get_field = winand::guest::MakeGuestJniFunction<void* (BIONIC_CALL *)(void*, void*, const char*, const char*)>(table, 94);
    const auto set_int_field = winand::guest::MakeGuestJniFunction<void (BIONIC_CALL *)(void*, void*, void*, int)>(table, 109);
    const auto set_string_field = [&](void* object, void* type, const char* field,
                                      std::wstring_view value) {
        auto* field_id = get_field(env, type, field, "Ljava/lang/String;");
        auto* text = make_string(value);
        if (!field_id || !text || exception_check(env)) return false;
        set_object_field(env, object, field_id, text);
        return !exception_check(env);
    };
    const auto set_int = [&](void* object, void* type, const char* field, int value) {
        auto* field_id = get_field(env, type, field, "I");
        if (!field_id || exception_check(env)) return false;
        set_int_field(env, object, field_id, value);
        return !exception_check(env);
    };
    const auto source_path = GuestPath(app.apk_files.front());
    // ApplicationInfo.dataDir is an Android path. The Bionic VFS maps this
    // path through WINAND_DATA, keeping Java, SQLite, and native callers on
    // the same package-scoped mount instead of exposing a host-drive path.
    const auto data_path = AppDataGuestPath(app.package_id);
    if (!set_string_field(app_info, app_info_class, "packageName", app.package_id) ||
        !set_string_field(app_info, app_info_class, "processName", app.package_id) ||
        !set_string_field(app_info, app_info_class, "sourceDir", source_path) ||
        !set_string_field(app_info, app_info_class, "publicSourceDir", source_path) ||
        !set_string_field(app_info, app_info_class, "dataDir", data_path) ||
        !set_string_field(app_info, app_info_class, "nativeLibraryDir", native_libraries) ||
        !set_int(app_info, app_info_class, "targetSdkVersion",
                 app.target_sdk_version ? static_cast<int>(app.target_sdk_version) : 35) ||
        !set_int(app_info, app_info_class, "theme", static_cast<int>(app.application_theme)) ||
        !set_int(app_info, app_info_class, "flags", 4)) {
        const auto detail = failed(L"Configuring ApplicationInfo");
        return detail.empty() ? L" ApplicationInfo is missing required package fields." : detail;
    }
    if (!app.application_class.empty() &&
        !set_string_field(app_info, app_info_class, "className", app.application_class)) {
        const auto detail = failed(L"Setting the Application class");
        return detail.empty() ? L" ApplicationInfo does not expose className." : detail;
    }
    if (app.apk_files.size() > 1) {
        auto* string_class = refs.Keep(find_class(env, "java/lang/String"));
        using NewObjectArray = void* (BIONIC_CALL *)(void*, int, void*, void*);
        using SetObjectArray = void (BIONIC_CALL *)(void*, void*, int, void*);
        const int count = static_cast<int>(app.apk_files.size() - 1);
        auto* splits = refs.Keep(winand::guest::MakeGuestJniFunction<NewObjectArray>(table, 172)(env, count, string_class, nullptr));
        for (int index = 0; splits && index < count; ++index) {
            const auto path = GuestPath(app.apk_files[static_cast<size_t>(index) + 1]);
            auto* split_path = make_string(path);
            if (!split_path) break;
            winand::guest::MakeGuestJniFunction<SetObjectArray>(table, 174)(env, splits, index, split_path);
        }
        auto* split_field = get_field(env, app_info_class, "splitSourceDirs", "[Ljava/lang/String;");
        if (!split_field || !splits || exception_check(env)) {
            const auto detail = failed(L"Configuring split APK paths");
            return detail.empty() ? L" Cannot construct split APK paths." : detail;
        }
        set_object_field(env, app_info, split_field, splits);
    }
    if (auto error = failed(L"Configuring ApplicationInfo"); !error.empty()) return error;

    auto* compatibility_class = refs.Keep(find_class(env, "android/content/res/CompatibilityInfo"));
    using GetStaticField = void* (BIONIC_CALL *)(void*, void*, const char*, const char*);
    using GetStaticObject = void* (BIONIC_CALL *)(void*, void*, void*);
    auto* compatibility_field_id = compatibility_class
        ? winand::guest::MakeGuestJniFunction<GetStaticField>(table, 144)(env, compatibility_class,
            "DEFAULT_COMPATIBILITY_INFO", "Landroid/content/res/CompatibilityInfo;") : nullptr;
    auto* compatibility_field = compatibility_field_id
        ? winand::guest::MakeGuestJniFunction<GetStaticObject>(table, 145)(env, compatibility_class, compatibility_field_id) : nullptr;
    if (auto error = failed(L"Reading default compatibility settings"); !error.empty()) return error;
    if (!compatibility_field) return L" Android compatibility settings are unavailable.";

    auto* loaded_apk_class = refs.Keep(find_class(env, "android/app/LoadedApk"));
    auto* loaded_apk_constructor = loaded_apk_class ? get_method(env, loaded_apk_class, "<init>",
        "(Landroid/app/ActivityThread;Landroid/content/pm/ApplicationInfo;Landroid/content/res/CompatibilityInfo;Ljava/lang/ClassLoader;ZZZ)V") : nullptr;
    if (!loaded_apk_constructor) return L" LoadedApk construction is unavailable.";
    JValue loaded_apk_arguments[7]{};
    loaded_apk_arguments[0].value.l = session.activity_thread();
    loaded_apk_arguments[1].value.l = app_info;
    loaded_apk_arguments[2].value.l = compatibility_field;
    loaded_apk_arguments[3].value.l = app_loader;
    loaded_apk_arguments[4].value.z = 0;
    loaded_apk_arguments[5].value.z = 1;
    loaded_apk_arguments[6].value.z = 0;
    auto* loaded_apk = refs.Keep(new_object(env, loaded_apk_class, loaded_apk_constructor,
                                             loaded_apk_arguments));
    if (auto error = failed(L"Constructing LoadedApk"); !error.empty()) return error;
    if (!loaded_apk) return L" LoadedApk construction failed.";
    std::wstring process_error;
    if (!session.BindProcess(app_info, loaded_apk, app.package_id, process_error))
        return L" " + process_error;

    // The prebuilt APK loader is already configured. Mark it as LoadedApk's
    // default and app loader so getClassLoader() does not construct a second
    // loader and install DexLoadReporter before a PackageManager exists.
    auto* app_factory_field = get_field(env, loaded_apk_class, "mAppComponentFactory",
                                        "Landroid/app/AppComponentFactory;");
    auto* app_factory = app_factory_field
        ? winand::guest::MakeGuestJniFunction<void* (BIONIC_CALL *)(void*, void*, void*)>(table, 95)(
              env, loaded_apk, app_factory_field)
        : nullptr;
    if (!app_factory || exception_check(env)) {
        const auto detail = failed(L"Reading the app component factory");
        return detail.empty() ? L" LoadedApk's app component factory is unavailable." : detail;
    }
    auto* app_factory_class = refs.Keep(find_class(env, "android/app/AppComponentFactory"));
    auto* instantiate_class_loader = app_factory_class
        ? get_method(env, app_factory_class, "instantiateClassLoader",
            "(Ljava/lang/ClassLoader;Landroid/content/pm/ApplicationInfo;)Ljava/lang/ClassLoader;")
        : nullptr;
    if (!instantiate_class_loader || exception_check(env)) {
        const auto detail = failed(L"Resolving AppComponentFactory.instantiateClassLoader");
        return detail.empty() ? L" AppComponentFactory.instantiateClassLoader is unavailable." : detail;
    }
    JValue loader_arguments[2]{};
    loader_arguments[0].value.l = app_loader;
    loader_arguments[1].value.l = app_info;
    auto* effective_loader = refs.Keep(call_object(env, app_factory,
        instantiate_class_loader, loader_arguments));
    if (auto error = failed(L"Running AppComponentFactory.instantiateClassLoader"); !error.empty())
        return error;
    if (!effective_loader) return L" AppComponentFactory returned no application ClassLoader.";

    std::wstring loaded_apk_error;
    if (!session.SetLoadedApkClassLoaders(loaded_apk, app_loader, effective_loader,
                                          loaded_apk_error))
        return L" Initializing LoadedApk class loaders failed: " + loaded_apk_error;

    auto* load_class = get_method(env, class_loader_class, "loadClass",
        "(Ljava/lang/String;)Ljava/lang/Class;");
    if (!load_class || exception_check(env)) {
        const auto detail = failed(L"Finding ClassLoader.loadClass");
        return detail.empty() ? L" ClassLoader.loadClass is unavailable." : detail;
    }
    JValue class_arguments[1]{};
    class_arguments[0].value.l = class_name;
    auto* activity_class = refs.Keep(call_object(env, effective_loader, load_class, class_arguments));
    if (auto error = failed(L"Loading the launcher Activity class"); !error.empty()) return error;
    if (!activity_class) return L" The launcher Activity class was not found in the APK files.";

    auto* context_impl_class = refs.Keep(find_class(env, "android/app/ContextImpl"));
    auto* create_context = context_impl_class ? get_static_method(env, context_impl_class, "createAppContext",
        "(Landroid/app/ActivityThread;Landroid/app/LoadedApk;)Landroid/app/ContextImpl;") : nullptr;
    if (!create_context) return L" ContextImpl.createAppContext is unavailable.";
    JValue context_arguments[2]{};
    context_arguments[0].value.l = session.activity_thread();
    context_arguments[1].value.l = loaded_apk;
    auto* app_context = refs.Keep(call_static_object(env, context_impl_class, create_context, context_arguments));
    if (auto error = failed(L"Creating the app ContextImpl"); !error.empty()) return error;
    if (!app_context) return L" App ContextImpl creation failed.";

    auto* activity_thread_class = refs.Keep(find_class(env, "android/app/ActivityThread"));
    auto* set_thread_field = activity_thread_class
        ? get_field(env, activity_thread_class, "mInstrumentation", "Landroid/app/Instrumentation;") : nullptr;
    if (!set_thread_field) return L" ActivityThread instrumentation field is unavailable.";
    set_object_field(env, session.activity_thread(), set_thread_field, instrumentation);
    const std::wstring application_name = app.application_class.empty()
        ? L"android.app.Application" : app.application_class;
    auto* new_application = get_method(env, instrumentation_class, "newApplication",
        "(Ljava/lang/ClassLoader;Ljava/lang/String;Landroid/content/Context;)Landroid/app/Application;");
    if (!new_application) return L" Instrumentation.newApplication is unavailable.";
    JValue application_arguments[3]{};
    application_arguments[0].value.l = effective_loader;
    application_arguments[1].value.l = make_string(application_name);
    application_arguments[2].value.l = app_context;
    if (!application_arguments[1].value.l) return L" Cannot create the Application class name.";
    auto* application = refs.Keep(call_object(env, instrumentation, new_application, application_arguments));
    if (auto error = failed(L"Creating the Android Application"); !error.empty()) return error;
    if (!application) return L" Instrumentation did not create an Application.";
    JValue single_argument[1]{};
    auto* initial_app_field = get_field(env, activity_thread_class, "mInitialApplication", "Landroid/app/Application;");
    if (!initial_app_field) return L" ActivityThread application field is unavailable.";
    set_object_field(env, session.activity_thread(), initial_app_field, application);
    auto* add_application = get_method(env, activity_thread_class, "addApplication", "(Landroid/app/Application;)V");
    if (add_application) {
        single_argument[0].value.l = application;
        winand::guest::MakeGuestJniFunction<void (BIONIC_CALL *)(void*, void*, void*, const void*)>(table, 63)(
            env, session.activity_thread(), add_application, single_argument);
    }
    if (auto error = failed(L"Registering the Android Application"); !error.empty()) return error;
    std::wstring bind_error;
    if (!session.BindApplication(loaded_apk, app_context, application, bind_error))
        return L" " + bind_error;
    log_phase("Application construction and binding");

    if (!app.startup_initializers.empty()) {
        using CallIntA = int (BIONIC_CALL *)(void*, void*, void*, const void*);
        using IsSameObject = unsigned char (BIONIC_CALL *)(void*, void*, void*);
        const auto call_int = winand::guest::MakeGuestJniFunction<CallIntA>(table, 51);
        const auto is_same_object = winand::guest::MakeGuestJniFunction<IsSameObject>(table, 24);
        auto* class_class = refs.Keep(find_class(env, "java/lang/Class"));
        auto* list_class = refs.Keep(find_class(env, "java/util/List"));
        if (auto error = failed(L"Finding AndroidX Startup reflection types"); !error.empty())
            return error;
        if (!class_class || !list_class)
            return L" AndroidX Startup reflection types are unavailable.";
        auto* class_get_name = get_method(env, class_class, "getName", "()Ljava/lang/String;");
        auto* list_size = get_method(env, list_class, "size", "()I");
        auto* list_get = get_method(env, list_class, "get", "(I)Ljava/lang/Object;");
        auto* string_class = refs.Keep(find_class(env, "java/lang/String"));
        auto* string_length = string_class
            ? get_method(env, string_class, "length", "()I") : nullptr;
        using GetStringChars = const std::uint16_t* (BIONIC_CALL *)(void*, void*, unsigned char*);
        using ReleaseStringChars = void (BIONIC_CALL *)(void*, void*, const std::uint16_t*);
        const auto get_string_chars = winand::guest::MakeGuestJniFunction<GetStringChars>(table, 165);
        const auto release_string_chars = winand::guest::MakeGuestJniFunction<ReleaseStringChars>(table, 166);
        if (!class_get_name || !list_size || !list_get || !string_length || exception_check(env)) {
            const auto detail = failed(L"Resolving AndroidX Startup reflection methods");
            return detail.empty() ? L" AndroidX Startup reflection methods are unavailable." : detail;
        }

        std::vector<void*> initializing;
        std::vector<void*> initialized;
        const auto already_seen = [&](const std::vector<void*>& values, void* type) {
            return std::ranges::any_of(values, [&](void* value) {
                return is_same_object(env, value, type) != 0;
            });
        };
        std::function<std::wstring(void*)> initialize_component;
        initialize_component = [&](void* initializer_class) -> std::wstring {
            if (already_seen(initialized, initializer_class)) return {};
            if (already_seen(initializing, initializer_class))
                return L" AndroidX Startup initializer dependency cycle detected.";
            initializing.push_back(refs.Keep(initializer_class));

            JValue no_arguments[1]{};
            auto* class_name_object = refs.Keep(call_object(env, initializer_class,
                                                             class_get_name, nullptr));
            if (auto error = failed(L"Reading AndroidX Startup initializer name"); !error.empty())
                return error;
            if (!class_name_object) return L" AndroidX Startup initializer has no class name.";
            const int class_name_length = call_int(env, class_name_object, string_length, nullptr);
            if (auto error = failed(L"Reading AndroidX Startup initializer name"); !error.empty())
                return error;
            const std::uint16_t* class_name_chars = get_string_chars(env, class_name_object, nullptr);
            if (auto error = failed(L"Reading AndroidX Startup initializer name"); !error.empty())
                return error;
            if (!class_name_chars) return L" AndroidX Startup initializer name could not be read.";
            const std::wstring initializer_name(
                reinterpret_cast<const wchar_t*>(class_name_chars),
                static_cast<size_t>(class_name_length));
            release_string_chars(env, class_name_object, class_name_chars);

            if (initializer_name == L"androidx.lifecycle.ProcessLifecycleInitializer") {
                std::fprintf(stderr,
                    "[WinAnd ART] Skipping AndroidX ProcessLifecycleInitializer because "
                    "provider discovery is unavailable\n");
                initializing.pop_back();
                initialized.push_back(initializer_class);
                return {};
            }

            auto* initializer_constructor = get_method(env, initializer_class, "<init>", "()V");
            auto* initializer = initializer_constructor
                ? refs.Keep(new_object(env, initializer_class, initializer_constructor, no_arguments))
                : nullptr;
            if (auto error = failed(L"Constructing AndroidX Startup initializer " + initializer_name);
                !error.empty()) return error;
            if (!initializer)
                return L" AndroidX Startup initializer has no public default constructor: " +
                    initializer_name + L".";

            auto* dependencies_method = get_method(env, initializer_class, "dependencies",
                "()Ljava/util/List;");
            auto* dependencies = dependencies_method
                ? refs.Keep(call_object(env, initializer, dependencies_method, nullptr)) : nullptr;
            if (auto error = failed(L"Reading AndroidX Startup initializer dependencies " + initializer_name);
                !error.empty()) return error;
            if (!dependencies)
                return L" AndroidX Startup initializer returned no dependency list: " +
                    initializer_name + L".";
            const int dependency_count = call_int(env, dependencies, list_size, nullptr);
            if (auto error = failed(L"Counting AndroidX Startup initializer dependencies " + initializer_name);
                !error.empty()) return error;
            for (int index = 0; index < dependency_count; ++index) {
                JValue index_argument[1]{};
                index_argument[0].value.i = index;
                auto* dependency_class = refs.Keep(call_object(env, dependencies, list_get,
                                                                index_argument));
                if (auto error = failed(L"Reading AndroidX Startup initializer dependency " + initializer_name);
                    !error.empty()) return error;
                if (!dependency_class)
                    return L" AndroidX Startup initializer returned a null dependency: " +
                        initializer_name + L".";
                if (auto error = initialize_component(dependency_class); !error.empty()) {
                    if (detail::IsOptionalProcessLifecycleFailure(
                            L"androidx.lifecycle.ProcessLifecycleInitializer", error)) {
                        std::fprintf(stderr,
                            "[WinAnd ART] AndroidX ProcessLifecycleInitializer requires provider "
                            "discovery; continuing without process lifecycle callbacks\n");
                        continue;
                    }
                    return error;
                }
            }

            auto* create = get_method(env, initializer_class, "create",
                "(Landroid/content/Context;)Ljava/lang/Object;");
            if (!create || exception_check(env)) {
                const auto detail = failed(L"Resolving AndroidX Startup initializer create " + initializer_name);
                return detail.empty() ? L" AndroidX Startup initializer create(Context) is unavailable: " +
                    initializer_name + L"." : detail;
            }
            JValue context_argument[1]{};
            context_argument[0].value.l = app_context;
            call_object(env, initializer, create, context_argument);
            if (auto error = failed(L"Running AndroidX Startup initializer " + initializer_name);
                !error.empty()) {
                if (detail::IsOptionalProcessLifecycleFailure(initializer_name, error)) {
                    std::fprintf(stderr,
                        "[WinAnd ART] AndroidX ProcessLifecycleInitializer requires provider "
                        "discovery; continuing without process lifecycle callbacks\n");
                    initializing.pop_back();
                    initialized.push_back(initializer_class);
                    return {};
                }
                return error;
            }
            initializing.pop_back();
            initialized.push_back(initializer_class);
            return {};
        };

        for (const auto& initializer_name : app.startup_initializers) {
            auto* class_name = make_string(initializer_name);
            JValue class_argument[1]{};
            class_argument[0].value.l = class_name;
            auto* initializer_class = class_name
                ? refs.Keep(call_object(env, effective_loader, load_class, class_argument)) : nullptr;
            if (auto error = failed(L"Loading AndroidX Startup initializer " + initializer_name);
                !error.empty()) return error;
            if (!initializer_class)
                return L" AndroidX Startup initializer class could not be loaded: " + initializer_name + L".";
            if (auto error = initialize_component(initializer_class); !error.empty()) {
                if (detail::IsOptionalProcessLifecycleFailure(initializer_name, error)) {
                    std::fprintf(stderr,
                        "[WinAnd ART] Skipping AndroidX Startup initializer %ls because "
                        "ProcessLifecycleInitializer requires provider discovery\n",
                        initializer_name.c_str());
                    continue;
                }
                return error;
            }
        }
        std::fprintf(stderr, "[WinAnd ART] AndroidX Startup initializers: %zu\n",
                     initialized.size());
    }

    log_phase("AndroidX Startup");
    auto* application_on_create = get_method(env, instrumentation_class, "callApplicationOnCreate",
        "(Landroid/app/Application;)V");
    if (!application_on_create) return L" Instrumentation.callApplicationOnCreate is unavailable.";
    single_argument[0].value.l = application;
    winand::guest::MakeGuestJniFunction<void (BIONIC_CALL *)(void*, void*, void*, const void*)>(table, 63)(
        env, instrumentation, application_on_create, single_argument);
    if (auto error = failed(L"Running Application.onCreate"); !error.empty()) return error;
    log_phase("Application.onCreate");

    auto* intent_class = refs.Keep(find_class(env, "android/content/Intent"));
    auto* intent_constructor = intent_class ? get_method(env, intent_class, "<init>", "()V") : nullptr;
    auto* intent = intent_constructor ? refs.Keep(new_object(env, intent_class, intent_constructor, nullptr)) : nullptr;
    auto* set_class_name = intent_class ? get_method(env, intent_class, "setClassName",
        "(Ljava/lang/String;Ljava/lang/String;)Landroid/content/Intent;") : nullptr;
    if (!intent || !set_class_name) return L" Launch Intent construction failed.";
    JValue component_arguments[2]{};
    component_arguments[0].value.l = make_string(app.package_id);
    component_arguments[1].value.l = class_name;
    if (!component_arguments[0].value.l) return L" Cannot create the Android package name.";
    call_object(env, intent, set_class_name, component_arguments);
    if (auto error = failed(L"Setting the launcher component"); !error.empty()) return error;

    auto* new_activity = get_method(env, instrumentation_class, "newActivity",
        "(Ljava/lang/ClassLoader;Ljava/lang/String;Landroid/content/Intent;)Landroid/app/Activity;");
    if (!new_activity) return L" Instrumentation.newActivity is unavailable.";
    JValue new_activity_arguments[3]{};
    new_activity_arguments[0].value.l = effective_loader;
    new_activity_arguments[1].value.l = class_name;
    new_activity_arguments[2].value.l = intent;
    auto* activity = refs.Keep(call_object(env, instrumentation, new_activity, new_activity_arguments));
    if (auto error = failed(L"Instantiating the launcher Activity"); !error.empty()) return error;
    if (!activity) return L" Instrumentation did not create the launcher Activity.";

    auto* activity_info_class = refs.Keep(find_class(env, "android/content/pm/ActivityInfo"));
    auto* activity_info_constructor = activity_info_class
        ? get_method(env, activity_info_class, "<init>", "()V") : nullptr;
    auto* activity_info = activity_info_constructor
        ? refs.Keep(new_object(env, activity_info_class, activity_info_constructor, nullptr)) : nullptr;
    if (!activity_info) return L" ActivityInfo construction failed.";
    if (!set_string_field(activity_info, activity_info_class, "packageName", app.package_id) ||
        !set_string_field(activity_info, activity_info_class, "name", app.launcher_activity) ||
        !set_int(activity_info, activity_info_class, "theme", static_cast<int>(
            app.activity_theme ? app.activity_theme : app.application_theme)))
        return L" Cannot configure the launcher ActivityInfo.";
    auto* activity_app_field = get_field(env, activity_info_class, "applicationInfo",
                                         "Landroid/content/pm/ApplicationInfo;");
    if (!activity_app_field) return L" ActivityInfo applicationInfo field is unavailable.";
    set_object_field(env, activity_info, activity_app_field, app_info);

    auto* activity_info_title = make_string(app.package_id);
    auto* configuration_class = refs.Keep(find_class(env, "android/content/res/Configuration"));
    auto* configuration_constructor = configuration_class
        ? get_method(env, configuration_class, "<init>", "()V") : nullptr;
    auto* configuration = configuration_constructor
        ? refs.Keep(new_object(env, configuration_class, configuration_constructor, nullptr)) : nullptr;
    if (!configuration || !activity_info_title) return L" Activity launch configuration is unavailable.";
    constexpr const char* attach_signature =
        "(Landroid/content/Context;Landroid/app/ActivityThread;Landroid/app/Instrumentation;Landroid/os/IBinder;ILandroid/app/Application;Landroid/content/Intent;Landroid/content/pm/ActivityInfo;Ljava/lang/CharSequence;Landroid/app/Activity;Ljava/lang/String;Landroid/app/Activity$NonConfigurationInstances;Landroid/content/res/Configuration;Ljava/lang/String;Lcom/android/internal/app/IVoiceInteractor;Landroid/view/Window;Landroid/view/ViewRootImpl$ActivityConfigCallback;Landroid/os/IBinder;Landroid/os/IBinder;)V";
    auto* attach_activity = activity_class ? get_method(env, activity_class, "attach", attach_signature) : nullptr;
    const char* attach_call_signature = attach_signature;
    if (!attach_activity && !exception_check(env)) {
        attach_call_signature =
            "(Landroid/content/Context;Landroid/app/ActivityThread;Landroid/app/Instrumentation;Landroid/os/IBinder;ILandroid/app/Application;Landroid/content/Intent;Landroid/content/pm/ActivityInfo;Ljava/lang/CharSequence;Landroid/app/Activity;Ljava/lang/String;Landroid/app/Activity$NonConfigurationInstances;Landroid/content/res/Configuration;Ljava/lang/String;Lcom/android/internal/app/IVoiceInteractor;Landroid/view/Window;Landroid/view/ViewRootImpl$ActivityConfigCallback;Landroid/os/IBinder;Landroid/os/IBinder;Landroid/os/IBinder;)V";
        attach_activity = get_method(env, activity_class, "attach", attach_call_signature);
    }
    if (!attach_activity || exception_check(env)) {
        const auto detail = exception_check(env) ? TakeJavaException(env) : std::wstring{};
        return detail.empty() ? L" Activity.attach overloads are unavailable."
                              : L" Activity.attach lookup failed: " + detail + L".";
    }
    JValue attach_arguments[20]{};
    attach_arguments[0].value.l = app_context;
    attach_arguments[1].value.l = session.activity_thread();
    attach_arguments[2].value.l = instrumentation;
    attach_arguments[4].value.i = 0;
    attach_arguments[5].value.l = application;
    attach_arguments[6].value.l = intent;
    attach_arguments[7].value.l = activity_info;
    attach_arguments[8].value.l = activity_info_title;
    attach_arguments[12].value.l = configuration;
    winand::guest::MakeGuestJniFunction<void (BIONIC_CALL *)(void*, void*, void*, const void*)>(table, 63)(
        env, activity, attach_activity, attach_arguments);
    if (auto error = failed(L"Attaching the launcher Activity"); !error.empty()) return error;

    // Keep the Activity and ActivityThread lifecycle controllers consistent.
    // The field is set by attach(), but verify it here because the runtime
    // invokes ActivityThread internals outside the framework's usual launch
    // transaction path.
    auto* activity_instrumentation_field = get_field(env, activity_class,
        "mInstrumentation", "Landroid/app/Instrumentation;");
    if (!activity_instrumentation_field || exception_check(env)) {
        const auto detail = failed(L"Resolving Activity.mInstrumentation");
        return detail.empty() ? L" Activity instrumentation field is unavailable." : detail;
    }
    using GetObjectField = void* (BIONIC_CALL *)(void*, void*, void*);
    using IsSameObject = unsigned char (BIONIC_CALL *)(void*, void*, void*);
    const auto get_object_field = winand::guest::MakeGuestJniFunction<GetObjectField>(table, 95);
    const auto is_same_object = winand::guest::MakeGuestJniFunction<IsSameObject>(table, 24);
    auto* attached_instrumentation = get_object_field(
        env, activity, activity_instrumentation_field);
    if (exception_check(env)) {
        const auto detail = failed(L"Reading Activity.mInstrumentation");
        return detail.empty() ? L" Reading Activity instrumentation raised a Java exception." : detail;
    }
    if (!attached_instrumentation) {
        set_object_field(env, activity, activity_instrumentation_field, instrumentation);
        if (auto error = failed(L"Installing Activity.mInstrumentation"); !error.empty()) return error;
        attached_instrumentation = get_object_field(env, activity, activity_instrumentation_field);
    }
    if (exception_check(env) || !attached_instrumentation ||
        !is_same_object(env, attached_instrumentation, instrumentation)) {
        const auto detail = failed(L"Verifying Activity.mInstrumentation");
        return detail.empty() ? L" Activity.attach did not retain the active Instrumentation." : detail;
    }
    auto* set_theme = get_method(env, activity_class, "setTheme", "(I)V");
    if (set_theme) {
        JValue theme_argument[1]{};
        theme_argument[0].value.i = static_cast<int>(app.activity_theme ? app.activity_theme : app.application_theme);
        winand::guest::MakeGuestJniFunction<void (BIONIC_CALL *)(void*, void*, void*, const void*)>(table, 63)(
            env, activity, set_theme, theme_argument);
    }
    auto* call_create = get_method(env, instrumentation_class, "callActivityOnCreate",
        "(Landroid/app/Activity;Landroid/os/Bundle;)V");
    auto* call_start = get_method(env, instrumentation_class, "callActivityOnStart", "(Landroid/app/Activity;)V");
    auto* call_resume = get_method(env, instrumentation_class, "callActivityOnResume", "(Landroid/app/Activity;)V");
    if (!call_create || !call_start || !call_resume) return L" Instrumentation lifecycle methods are unavailable.";
    JValue lifecycle_arguments[2]{};
    lifecycle_arguments[0].value.l = activity;
    log_phase("Activity construction and attachment");
    winand::guest::MakeGuestJniFunction<void (BIONIC_CALL *)(void*, void*, void*, const void*)>(table, 63)(
        env, instrumentation, call_create, lifecycle_arguments);
    if (auto error = failed(L"Running Activity.onCreate"); !error.empty()) return error;
    log_phase("Activity.onCreate");
    single_argument[0].value.l = activity;
    winand::guest::MakeGuestJniFunction<void (BIONIC_CALL *)(void*, void*, void*, const void*)>(table, 63)(
        env, instrumentation, call_start, single_argument);
    if (auto error = failed(L"Running Activity.onStart"); !error.empty()) return error;
    winand::guest::MakeGuestJniFunction<void (BIONIC_CALL *)(void*, void*, void*, const void*)>(table, 63)(
        env, instrumentation, call_resume, single_argument);
    if (auto error = failed(L"Running Activity.onResume"); !error.empty()) return error;
    log_phase("Activity.onStart and onResume");

    // Do not attach the DecorView through WindowManager yet. That path requires
    // a gralloc mapper, BufferQueue, and EGL/GPU backend interoperable with the
    // Win32 D3D surface. When no such GPU backend is available, the bridge
    // attaches the DecorView to a detached ViewRootImpl and uses Bitmap drawing
    // as the configured software fallback.

    auto* retained_loader = session.NewGlobalReference(effective_loader);
    auto* retained_activity = session.NewGlobalReference(activity);
    if (!retained_loader || !retained_activity) {
        session.DeleteGlobalReference(retained_loader);
        session.DeleteGlobalReference(retained_activity);
        if (exception_check(env)) exception_clear(env);
        return L" The launcher Activity could not be retained in the ART session.";
    }
    session.SetAppObjects(retained_loader, retained_activity);
    loaded = true;
    return L" APK Application and launcher Activity were created and resumed; "
        L"the renderer will use the available configured backend: " +
        app.launcher_activity + L".";
}

} // namespace

JavaVmSession::JavaVmSession(void* vm, void* env, DestroyFunction destroy,
                             void** android_runtime_vm_slot) noexcept
    : vm_(vm), env_(env), destroy_(destroy),
      android_runtime_vm_slot_(android_runtime_vm_slot) {
    if (android_runtime_vm_slot_) *android_runtime_vm_slot_ = vm_;
}

JavaVmSession::~JavaVmSession() {
    Destroy();
}

bool JavaVmSession::DisableDexClassLoaderReporter(std::wstring& error) const {
    error.clear();
    if (!env_) {
        error = L"ART has no JNI environment for app class-loader setup.";
        return false;
    }

    const auto* table = *static_cast<void***>(env_);
    using FindClass = void* (BIONIC_CALL *)(void*, const char*);
    using GetStaticMethod = void* (BIONIC_CALL *)(void*, void*, const char*, const char*);
    using CallStaticVoid = void (BIONIC_CALL *)(void*, void*, void*, const void*);
    using ExceptionCheck = unsigned char (BIONIC_CALL *)(void*);
    const auto find_class = winand::guest::MakeGuestJniFunction<FindClass>(table, 6);
    const auto get_static_method = winand::guest::MakeGuestJniFunction<GetStaticMethod>(table, 113);
    const auto call_static_void = winand::guest::MakeGuestJniFunction<CallStaticVoid>(table, 143);
    const auto exception_check = winand::guest::MakeGuestJniFunction<ExceptionCheck>(table, 228);
    auto* loader = find_class(env_, "dalvik/system/BaseDexClassLoader");
    if (exception_check(env_)) {
        const auto detail = TakeJavaException(env_);
        error = detail.empty() ? L"Could not load Android's BaseDexClassLoader."
                               : L"Could not load Android's BaseDexClassLoader: " + detail + L".";
        return false;
    }
    if (!loader) {
        error = L"Android's BaseDexClassLoader is unavailable.";
        return false;
    }
    auto* set_reporter = get_static_method(env_, loader, "setReporter",
        "(Ldalvik/system/BaseDexClassLoader$Reporter;)V");
    if (exception_check(env_)) {
        const auto detail = TakeJavaException(env_);
        error = detail.empty() ? L"Could not resolve Android's optional dex-load reporter."
                               : L"Could not resolve Android's optional dex-load reporter: " + detail + L".";
        return false;
    }
    if (!set_reporter) {
        error = L"Android's optional dex-load reporter is unavailable.";
        return false;
    }

    JValue arguments[1]{};
    call_static_void(env_, loader, set_reporter, arguments);
    if (exception_check(env_)) {
        const auto detail = TakeJavaException(env_);
        error = detail.empty() ? L"Could not disable Android's optional dex-load reporter."
                               : L"Could not disable Android's optional dex-load reporter: " + detail + L".";
        return false;
    }
    return true;
}

bool JavaVmSession::BindProcess(void* app_info, void* loaded_apk,
                                std::wstring_view process_name, std::wstring& error) const {
    error.clear();
    if (!env_ || !activity_thread_ || !app_info || !loaded_apk ||
        process_name.empty() || process_name.size() > INT_MAX) {
        error = L"Android process binding inputs are unavailable.";
        return false;
    }

    const auto* table = *static_cast<void***>(env_);
    using FindClass = void* (BIONIC_CALL *)(void*, const char*);
    using GetMethod = void* (BIONIC_CALL *)(void*, void*, const char*, const char*);
    using GetField = void* (BIONIC_CALL *)(void*, void*, const char*, const char*);
    using NewObject = void* (BIONIC_CALL *)(void*, void*, void*, const JValue*);
    using NewString = void* (BIONIC_CALL *)(void*, const std::uint16_t*, int);
    using SetObjectField = void (BIONIC_CALL *)(void*, void*, void*, void*);
    using DeleteLocal = void (BIONIC_CALL *)(void*, void*);
    using ExceptionCheck = unsigned char (BIONIC_CALL *)(void*);
    const auto find_class = winand::guest::MakeGuestJniFunction<FindClass>(table, 6);
    const auto get_method = winand::guest::MakeGuestJniFunction<GetMethod>(table, 33);
    const auto get_field = winand::guest::MakeGuestJniFunction<GetField>(table, 94);
    const auto new_object = winand::guest::MakeGuestJniFunction<NewObject>(table, 30);
    const auto new_string = winand::guest::MakeGuestJniFunction<NewString>(table, 163);
    const auto set_object_field = winand::guest::MakeGuestJniFunction<SetObjectField>(table, 104);
    const auto delete_local = winand::guest::MakeGuestJniFunction<DeleteLocal>(table, 23);
    const auto exception_check = winand::guest::MakeGuestJniFunction<ExceptionCheck>(table, 228);

    auto* thread_type = find_class(env_, "android/app/ActivityThread");
    auto* bind_type = thread_type && !exception_check(env_)
        ? find_class(env_, "android/app/ActivityThread$AppBindData") : nullptr;
    auto* constructor = bind_type && !exception_check(env_)
        ? get_method(env_, bind_type, "<init>", "()V") : nullptr;
    auto* binding = constructor && !exception_check(env_)
        ? new_object(env_, bind_type, constructor, nullptr) : nullptr;
    auto* name = binding && !exception_check(env_)
        ? new_string(env_, reinterpret_cast<const std::uint16_t*>(process_name.data()),
                     static_cast<int>(process_name.size())) : nullptr;
    auto* process_field = name && !exception_check(env_)
        ? get_field(env_, bind_type, "processName", "Ljava/lang/String;") : nullptr;
    auto* app_info_field = process_field && !exception_check(env_)
        ? get_field(env_, bind_type, "appInfo", "Landroid/content/pm/ApplicationInfo;") : nullptr;
    auto* info_field = app_info_field && !exception_check(env_)
        ? get_field(env_, bind_type, "info", "Landroid/app/LoadedApk;") : nullptr;
    auto* bound_field = info_field && !exception_check(env_)
        ? get_field(env_, thread_type, "mBoundApplication",
                    "Landroid/app/ActivityThread$AppBindData;") : nullptr;
    if (bound_field && !exception_check(env_)) {
        set_object_field(env_, binding, process_field, name);
        if (!exception_check(env_)) set_object_field(env_, binding, app_info_field, app_info);
        if (!exception_check(env_)) set_object_field(env_, binding, info_field, loaded_apk);
        if (!exception_check(env_)) set_object_field(env_, activity_thread_, bound_field, binding);
    }
    const bool failed = !bound_field || exception_check(env_);
    const auto detail = exception_check(env_) ? TakeJavaException(env_) : std::wstring{};
    if (name) delete_local(env_, name);
    if (binding) delete_local(env_, binding);
    if (bind_type) delete_local(env_, bind_type);
    if (thread_type) delete_local(env_, thread_type);
    if (failed) {
        error = detail.empty() ? L"Android process binding fields are unavailable."
                               : L"Android process binding failed: " + detail + L".";
    }
    return !failed;
}

bool JavaVmSession::BindApplication(void* loaded_apk, void* app_context,
                                    void* application, std::wstring& error) const {
    error.clear();
    if (!env_ || !loaded_apk || !app_context || !application) {
        error = L"Android application binding inputs are unavailable.";
        return false;
    }

    const auto* table = *static_cast<void***>(env_);
    using GetObjectClass = void* (BIONIC_CALL *)(void*, void*);
    using GetField = void* (BIONIC_CALL *)(void*, void*, const char*, const char*);
    using GetMethod = void* (BIONIC_CALL *)(void*, void*, const char*, const char*);
    using SetObjectField = void (BIONIC_CALL *)(void*, void*, void*, void*);
    using CallVoid = void (BIONIC_CALL *)(void*, void*, void*, const JValue*);
    using DeleteLocal = void (BIONIC_CALL *)(void*, void*);
    using ExceptionCheck = unsigned char (BIONIC_CALL *)(void*);
    const auto get_object_class = winand::guest::MakeGuestJniFunction<GetObjectClass>(table, 31);
    const auto get_field = winand::guest::MakeGuestJniFunction<GetField>(table, 94);
    const auto get_method = winand::guest::MakeGuestJniFunction<GetMethod>(table, 33);
    const auto set_object_field = winand::guest::MakeGuestJniFunction<SetObjectField>(table, 104);
    const auto call_void = winand::guest::MakeGuestJniFunction<CallVoid>(table, 63);
    const auto delete_local = winand::guest::MakeGuestJniFunction<DeleteLocal>(table, 23);
    const auto exception_check = winand::guest::MakeGuestJniFunction<ExceptionCheck>(table, 228);
    auto* context_type = get_object_class(env_, app_context);
    auto* loaded_apk_type = context_type && !exception_check(env_)
        ? get_object_class(env_, loaded_apk) : nullptr;
    auto* set_outer_context = loaded_apk_type && !exception_check(env_)
        ? get_method(env_, context_type, "setOuterContext", "(Landroid/content/Context;)V") : nullptr;
    auto* application_field = set_outer_context && !exception_check(env_)
        ? get_field(env_, loaded_apk_type, "mApplication", "Landroid/app/Application;") : nullptr;
    if (!application_field || exception_check(env_)) {
        const auto detail = exception_check(env_) ? TakeJavaException(env_) : std::wstring{};
        if (loaded_apk_type) delete_local(env_, loaded_apk_type);
        if (context_type) delete_local(env_, context_type);
        error = detail.empty() ? L"Android application context fields are unavailable."
                               : L"Android application context fields are unavailable: " + detail + L".";
        return false;
    }

    JValue arguments[1]{};
    arguments[0].value.l = application;
    call_void(env_, app_context, set_outer_context, arguments);
    if (!exception_check(env_))
        set_object_field(env_, loaded_apk, application_field, application);
    const bool failed = exception_check(env_) != 0;
    const auto detail = failed ? TakeJavaException(env_) : std::wstring{};
    delete_local(env_, loaded_apk_type);
    delete_local(env_, context_type);
    if (failed) {
        error = detail.empty() ? L"Could not bind the Android Application to its ContextImpl."
                               : L"Could not bind the Android Application to its ContextImpl: " + detail + L".";
    }
    return !failed;
}

bool JavaVmSession::SetLoadedApkClassLoaders(void* loaded_apk, void* default_loader,
                                            void* application_loader,
                                            std::wstring& error) const {
    error.clear();
    if (!env_ || !loaded_apk || !default_loader || !application_loader) {
        error = L"ART or the LoadedApk class-loader inputs are unavailable.";
        return false;
    }

    const auto* table = *static_cast<void***>(env_);
    using GetObjectClass = void* (BIONIC_CALL *)(void*, void*);
    using GetField = void* (BIONIC_CALL *)(void*, void*, const char*, const char*);
    using SetObjectField = void (BIONIC_CALL *)(void*, void*, void*, void*);
    using DeleteLocal = void (BIONIC_CALL *)(void*, void*);
    using ExceptionCheck = unsigned char (BIONIC_CALL *)(void*);
    const auto get_object_class = winand::guest::MakeGuestJniFunction<GetObjectClass>(table, 31);
    const auto get_field = winand::guest::MakeGuestJniFunction<GetField>(table, 94);
    const auto set_object_field = winand::guest::MakeGuestJniFunction<SetObjectField>(table, 104);
    const auto delete_local = winand::guest::MakeGuestJniFunction<DeleteLocal>(table, 23);
    const auto exception_check = winand::guest::MakeGuestJniFunction<ExceptionCheck>(table, 228);
    auto* type = get_object_class(env_, loaded_apk);
    if (!type || exception_check(env_)) {
        const auto detail = TakeJavaException(env_);
        error = detail.empty() ? L"Could not inspect LoadedApk fields."
                               : L"Could not inspect LoadedApk fields: " + detail + L".";
        return false;
    }

    auto* default_field = get_field(env_, type, "mDefaultClassLoader", "Ljava/lang/ClassLoader;");
    auto* application_field = get_field(env_, type, "mClassLoader", "Ljava/lang/ClassLoader;");
    if (!default_field || !application_field || exception_check(env_)) {
        const auto detail = TakeJavaException(env_);
        if (type) delete_local(env_, type);
        error = detail.empty() ? L"LoadedApk class-loader fields are unavailable."
                               : L"LoadedApk class-loader fields are unavailable: " + detail + L".";
        return false;
    }

    set_object_field(env_, loaded_apk, default_field, default_loader);
    if (!exception_check(env_))
        set_object_field(env_, loaded_apk, application_field, application_loader);
    const bool failed = exception_check(env_) != 0;
    const auto detail = failed ? TakeJavaException(env_) : std::wstring{};
    delete_local(env_, type);
    if (failed) {
        error = detail.empty() ? L"Could not initialize LoadedApk class loaders."
                               : L"Could not initialize LoadedApk class loaders: " + detail + L".";
        return false;
    }
    return true;
}

void* JavaVmSession::NewGlobalReference(void* local_reference) const noexcept {
    if (!env_ || !local_reference) return nullptr;
    try {
            const auto* table = *static_cast<void***>(env_);
            using NewGlobal = void* (BIONIC_CALL *)(void*, void*);
            return winand::guest::MakeGuestJniFunction<NewGlobal>(table, 21)(env_, local_reference);
    } catch (...) {
        return nullptr;
    }
}

void JavaVmSession::DeleteGlobalReference(void* global_reference) const noexcept {
    if (!env_ || !global_reference) return;
    try {
            const auto* table = *static_cast<void***>(env_);
            using DeleteGlobal = void (BIONIC_CALL *)(void*, void*);
            winand::guest::MakeGuestJniFunction<DeleteGlobal>(table, 22)(env_, global_reference);
    } catch (...) {
    }
}

void JavaVmSession::SetActivityObjects(void* activity_thread, void* system_context) noexcept {
    activity_thread_ = activity_thread;
    system_context_ = system_context;
}

void JavaVmSession::SetAppObjects(void* class_loader, void* launcher_activity) noexcept {
    app_class_loader_ = class_loader;
    launcher_activity_ = launcher_activity;
    activity_generation_ = 1;
}

bool JavaVmSession::StartActivity(std::wstring_view package, std::wstring_view class_name,
                                 std::wstring& error) {
    error.clear();
    if (!env_ || !activity_thread_ || !system_context_ || !app_class_loader_ ||
        !launcher_activity_ || package.empty() || class_name.empty()) {
        error = L"Android Activity launch is missing its bound application state.";
        return false;
    }
    static_assert(sizeof(wchar_t) == sizeof(char16_t));
    const auto* table = *static_cast<void***>(env_);
    using PushLocalFrame = int (BIONIC_CALL *)(void*, int);
    using PopLocalFrame = void* (BIONIC_CALL *)(void*, void*);
    if (winand::guest::MakeGuestJniFunction<PushLocalFrame>(table, 19)(env_, 64) != 0) {
        error = L"ART could not allocate local references for the Activity launch.";
        return false;
    }
    struct LocalFrame final {
        void* env;
        ~LocalFrame() {
            try {
                    const auto* functions = *static_cast<void***>(env);
                    winand::guest::MakeGuestJniFunction<PopLocalFrame>(functions, 20)(env, nullptr);
            } catch (...) {
            }
        }
    } frame{env_};

    using FindClass = void* (BIONIC_CALL *)(void*, const char*);
    using GetMethod = void* (BIONIC_CALL *)(void*, void*, const char*, const char*);
    using GetField = void* (BIONIC_CALL *)(void*, void*, const char*, const char*);
    using GetObjectField = void* (BIONIC_CALL *)(void*, void*, void*);
    using GetIntField = int (BIONIC_CALL *)(void*, void*, void*);
    using SetObjectField = void (BIONIC_CALL *)(void*, void*, void*, void*);
    using NewString = void* (BIONIC_CALL *)(void*, const uint16_t*, int);
    using NewObject = void* (BIONIC_CALL *)(void*, void*, void*, const JValue*);
    using CallObject = void* (BIONIC_CALL *)(void*, void*, void*, const JValue*);
    using CallVoid = void (BIONIC_CALL *)(void*, void*, void*, const JValue*);
    using ExceptionCheck = unsigned char (BIONIC_CALL *)(void*);
    using NewGlobal = void* (BIONIC_CALL *)(void*, void*);
    using DeleteGlobal = void (BIONIC_CALL *)(void*, void*);
    const auto find_class = winand::guest::MakeGuestJniFunction<FindClass>(table, 6);
    const auto get_method = winand::guest::MakeGuestJniFunction<GetMethod>(table, 33);
    const auto get_field = winand::guest::MakeGuestJniFunction<GetField>(table, 94);
    const auto get_object_field = winand::guest::MakeGuestJniFunction<GetObjectField>(table, 95);
    const auto get_int_field = winand::guest::MakeGuestJniFunction<GetIntField>(table, 100);
    const auto set_object_field = winand::guest::MakeGuestJniFunction<SetObjectField>(table, 104);
    const auto new_string = winand::guest::MakeGuestJniFunction<NewString>(table, 163);
    const auto new_object = winand::guest::MakeGuestJniFunction<NewObject>(table, 30);
    const auto call_object = winand::guest::MakeGuestJniFunction<CallObject>(table, 36);
    const auto call_void = winand::guest::MakeGuestJniFunction<CallVoid>(table, 63);
    const auto has_exception = winand::guest::MakeGuestJniFunction<ExceptionCheck>(table, 228);
    const auto delete_global = winand::guest::MakeGuestJniFunction<DeleteGlobal>(table, 22);
    const auto make_string = [&](std::wstring_view text) -> void* {
        return new_string(env_, reinterpret_cast<const uint16_t*>(text.data()),
                          static_cast<int>(text.size()));
    };
    const auto failed = [&](std::wstring_view operation) {
        if (!has_exception(env_)) return false;
        auto detail = TakeJavaException(env_);
        error.assign(operation);
        if (!detail.empty()) {
            error.append(L": ");
            error.append(detail);
        }
        return true;
    };
    const auto call = [&](void* object, void* method, const JValue* args = nullptr) {
        return object && method ? call_object(env_, object, method, args) : nullptr;
    };

    auto* activity_type = find_class(env_, "android/app/Activity");
    auto* old_activity = launcher_activity_;
    auto* base_context_method = activity_type
        ? get_method(env_, activity_type, "getBaseContext", "()Landroid/content/Context;") : nullptr;
    auto* application_method = activity_type
        ? get_method(env_, activity_type, "getApplication", "()Landroid/app/Application;") : nullptr;
    auto* old_context = call(old_activity, base_context_method);
    auto* application = call(old_activity, application_method);
    auto* instrumentation_field = activity_type
        ? get_field(env_, activity_type, "mInstrumentation", "Landroid/app/Instrumentation;") : nullptr;
    auto* activity_window_field = activity_type
        ? get_field(env_, activity_type, "mWindow", "Landroid/view/Window;") : nullptr;
    auto* activity_info_field = activity_type
        ? get_field(env_, activity_type, "mActivityInfo", "Landroid/content/pm/ActivityInfo;") : nullptr;
    auto* instrumentation = instrumentation_field
        ? get_object_field(env_, old_activity, instrumentation_field) : nullptr;
    auto* old_activity_info = activity_info_field
        ? get_object_field(env_, old_activity, activity_info_field) : nullptr;
    if (failed(L"Reading the current Activity launch state") || !activity_type || !old_context ||
        !application || !instrumentation || !old_activity_info || !activity_window_field) {
        if (error.empty()) error = L"The current Activity is missing its context or lifecycle state.";
        return false;
    }

    auto* loader_type = find_class(env_, "java/lang/ClassLoader");
    auto* load_class = loader_type
        ? get_method(env_, loader_type, "loadClass", "(Ljava/lang/String;)Ljava/lang/Class;") : nullptr;
    auto* target_name = make_string(class_name);
    JValue load_args[1]{};
    load_args[0].value.l = target_name;
    auto* target_type = call(app_class_loader_, load_class, load_args);
    if (failed(L"Loading the requested Activity class") || !target_type) {
        if (error.empty()) error = L"The requested Activity class is unavailable in the APK class loader.";
        return false;
    }

    auto* intent_type = find_class(env_, "android/content/Intent");
    auto* intent_constructor = intent_type ? get_method(env_, intent_type, "<init>",
        "(Landroid/content/Context;Ljava/lang/Class;)V") : nullptr;
    JValue intent_args[2]{};
    intent_args[0].value.l = old_context;
    intent_args[1].value.l = target_type;
    auto* intent = intent_constructor ? new_object(env_, intent_type, intent_constructor, intent_args) : nullptr;
    if (failed(L"Constructing the Activity Intent") || !intent) {
        if (error.empty()) error = L"Android could not construct the requested Activity Intent.";
        return false;
    }

    auto* activity_info_type = find_class(env_, "android/content/pm/ActivityInfo");
    auto* info_constructor = activity_info_type ? get_method(env_, activity_info_type, "<init>",
        "(Landroid/content/pm/ActivityInfo;)V") : nullptr;
    JValue info_args[1]{};
    info_args[0].value.l = old_activity_info;
    auto* activity_info = info_constructor
        ? new_object(env_, activity_info_type, info_constructor, info_args) : nullptr;
    auto* package_field = activity_info_type
        ? get_field(env_, activity_info_type, "packageName", "Ljava/lang/String;") : nullptr;
    auto* name_field = activity_info_type
        ? get_field(env_, activity_info_type, "name", "Ljava/lang/String;") : nullptr;
    auto* theme_field = activity_info_type
        ? get_field(env_, activity_info_type, "theme", "I") : nullptr;
    auto* application_info_field = activity_info_type
        ? get_field(env_, activity_info_type, "applicationInfo",
            "Landroid/content/pm/ApplicationInfo;") : nullptr;
    auto* old_application_info = application_info_field
        ? get_object_field(env_, old_activity_info, application_info_field) : nullptr;
    auto* application_info_type = find_class(env_, "android/content/pm/ApplicationInfo");
    auto* application_theme_field = application_info_type
        ? get_field(env_, application_info_type, "theme", "I") : nullptr;
    auto* package_string = make_string(package);
    auto* class_string = make_string(class_name);
    if (!activity_info || !package_field || !name_field || !theme_field ||
        !application_info_field || !old_application_info || !application_theme_field ||
        !package_string || !class_string) {
        if (failed(L"Preparing ActivityInfo")) return false;
        error = L"Android ActivityInfo is missing the fields required for a same-package launch.";
        return false;
    }
    set_object_field(env_, activity_info, package_field, package_string);
    set_object_field(env_, activity_info, name_field, class_string);
    if (failed(L"Configuring ActivityInfo")) return false;
    const int previous_activity_theme = get_int_field(env_, old_activity_info, theme_field);
    const int application_theme = get_int_field(env_, old_application_info,
                                                application_theme_field);
    const int theme = application_theme ? application_theme : previous_activity_theme;
    winand::guest::MakeGuestJniFunction<void (BIONIC_CALL *)(void*, void*, void*, int)>(table, 109)(
        env_, activity_info, theme_field, theme);
    if (failed(L"Configuring the target Activity theme")) return false;

    auto* new_activity_method = instrumentation
        ? get_method(env_, find_class(env_, "android/app/Instrumentation"), "newActivity",
            "(Ljava/lang/ClassLoader;Ljava/lang/String;Landroid/content/Intent;)Landroid/app/Activity;")
        : nullptr;
    JValue new_activity_args[3]{};
    new_activity_args[0].value.l = app_class_loader_;
    new_activity_args[1].value.l = class_string;
    new_activity_args[2].value.l = intent;
    auto* activity = call(instrumentation, new_activity_method, new_activity_args);
    if (failed(L"Instantiating the requested Activity") || !activity) {
        if (error.empty()) error = L"Instrumentation could not instantiate the requested Activity.";
        return false;
    }

    constexpr const char* attach_signature =
        "(Landroid/content/Context;Landroid/app/ActivityThread;Landroid/app/Instrumentation;Landroid/os/IBinder;ILandroid/app/Application;Landroid/content/Intent;Landroid/content/pm/ActivityInfo;Ljava/lang/CharSequence;Landroid/app/Activity;Ljava/lang/String;Landroid/app/Activity$NonConfigurationInstances;Landroid/content/res/Configuration;Ljava/lang/String;Lcom/android/internal/app/IVoiceInteractor;Landroid/view/Window;Landroid/view/ViewRootImpl$ActivityConfigCallback;Landroid/os/IBinder;Landroid/os/IBinder;)V";
    auto* attach = get_method(env_, activity_type, "attach", attach_signature);
    auto* configuration_type = find_class(env_, "android/content/res/Configuration");
    auto* configuration_constructor = configuration_type
        ? get_method(env_, configuration_type, "<init>", "()V") : nullptr;
    auto* configuration = configuration_constructor
        ? new_object(env_, configuration_type, configuration_constructor, nullptr) : nullptr;
    auto* title = make_string(package);
    if (!attach || !configuration || !title) {
        if (failed(L"Preparing Activity attachment")) return false;
        error = L"Android Activity.attach or launch Configuration is unavailable.";
        return false;
    }
    JValue attach_args[20]{};
    attach_args[0].value.l = old_context;
    attach_args[1].value.l = activity_thread_;
    attach_args[2].value.l = instrumentation;
    attach_args[5].value.l = application;
    attach_args[6].value.l = intent;
    attach_args[7].value.l = activity_info;
    attach_args[8].value.l = title;
    attach_args[12].value.l = configuration;
    winand::guest::MakeGuestJniFunction<void (BIONIC_CALL *)(void*, void*, void*, const void*)>(table, 63)(
        env_, activity, attach, attach_args);
    if (failed(L"Attaching the requested Activity")) return false;

    auto* set_theme = get_method(env_, activity_type, "setTheme", "(I)V");
    if (set_theme) {
        JValue theme_args[1]{};
        theme_args[0].value.i = theme;
        winand::guest::MakeGuestJniFunction<void (BIONIC_CALL *)(void*, void*, void*, const void*)>(table, 63)(
            env_, activity, set_theme, theme_args);
    }
    auto* instrumentation_type = find_class(env_, "android/app/Instrumentation");
    auto* pause = instrumentation_type ? get_method(env_, instrumentation_type,
        "callActivityOnPause", "(Landroid/app/Activity;)V") : nullptr;
    auto* stop = instrumentation_type ? get_method(env_, instrumentation_type,
        "callActivityOnStop", "(Landroid/app/Activity;)V") : nullptr;
    auto* create = instrumentation_type ? get_method(env_, instrumentation_type,
        "callActivityOnCreate", "(Landroid/app/Activity;Landroid/os/Bundle;)V") : nullptr;
    auto* start = instrumentation_type ? get_method(env_, instrumentation_type,
        "callActivityOnStart", "(Landroid/app/Activity;)V") : nullptr;
    auto* resume = instrumentation_type ? get_method(env_, instrumentation_type,
        "callActivityOnResume", "(Landroid/app/Activity;)V") : nullptr;
    if (!pause || !stop || !create || !start || !resume) {
        error = L"Android Instrumentation lifecycle methods are unavailable.";
        return false;
    }
    JValue lifecycle_args[2]{};
    lifecycle_args[0].value.l = old_activity;
    call_void(env_, instrumentation, pause, lifecycle_args);
    if (failed(L"Pausing the previous Activity")) return false;
    call_void(env_, instrumentation, stop, lifecycle_args);
    if (failed(L"Stopping the previous Activity")) return false;

    // WinAnd owns one attached Android ViewRootImpl and one Win32 host window.
    // Reuse that Window for same-process Activity transitions so ComposeView
    // receives normal attach callbacks instead of attempting to create a
    // second WindowRoot against the deliberately minimal WindowSession.
    auto* window = get_object_field(env_, old_activity, activity_window_field);
    auto* window_type = find_class(env_, "android/view/Window");
    auto* set_window_callback = window_type
        ? get_method(env_, window_type, "setCallback", "(Landroid/view/Window$Callback;)V") : nullptr;
    if (!window || !set_window_callback) {
        if (failed(L"Preparing the shared Activity Window")) return false;
        error = L"Android could not reuse the attached Window for the requested Activity.";
        return false;
    }
    set_object_field(env_, activity, activity_window_field, window);
    JValue callback_args[1]{};
    callback_args[0].value.l = activity;
    call_void(env_, window, set_window_callback, callback_args);
    if (failed(L"Attaching the requested Activity to the shared Window")) return false;

    lifecycle_args[0].value.l = activity;
    lifecycle_args[1].value.l = nullptr;
    call_void(env_, instrumentation, create, lifecycle_args);
    if (failed(L"Running the requested Activity onCreate")) return false;
    lifecycle_args[1].value.l = activity;
    call_void(env_, instrumentation, start, lifecycle_args);
    if (failed(L"Running the requested Activity onStart")) return false;
    call_void(env_, instrumentation, resume, lifecycle_args);
    if (failed(L"Running the requested Activity onResume")) return false;

    auto* retained = winand::guest::MakeGuestJniFunction<NewGlobal>(table, 21)(env_, activity);
    if (!retained) {
        if (failed(L"Retaining the new Activity")) return false;
        error = L"ART could not retain the requested Activity.";
        return false;
    }
    launcher_activity_ = retained;
    ++activity_generation_;
    delete_global(env_, old_activity);
    const std::wstring logged_class(class_name);
    std::fwprintf(stderr, L"[WinAnd ART] Activity launched: %ls\n", logged_class.c_str());
    return true;
}

bool JavaVmSession::SetMainLooperObjects(void* looper, void* handler, void* looper_class,
                                         void* loop_once,
                                         void* enqueue_message, std::int64_t identity,
                                         int threshold_override, void* delayed, void* pending) noexcept {
    auto* retained_looper = NewGlobalReference(looper);
    auto* retained_handler = NewGlobalReference(handler);
    auto* retained_class = NewGlobalReference(looper_class);
    if (!retained_looper || !retained_handler || !retained_class) {
        DeleteGlobalReference(retained_looper);
        DeleteGlobalReference(retained_handler);
        DeleteGlobalReference(retained_class);
        return false;
    }
    DeleteGlobalReference(main_looper_);
    DeleteGlobalReference(main_handler_);
    DeleteGlobalReference(looper_class_);
    main_looper_ = retained_looper;
    main_handler_ = retained_handler;
    looper_class_ = retained_class;
    loop_once_ = loop_once;
    enqueue_message_ = enqueue_message;
    delayed_message_ = delayed;
    has_message_ = pending;
    looper_identity_ = identity;
    looper_threshold_override_ = threshold_override;
    return true;
}

bool JavaVmSession::PumpMainLooper(std::wstring& error) const {
    error.clear();
    if (!env_ || !main_looper_ || !looper_class_ || !loop_once_) {
        error = L"Android main Looper integration is unavailable.";
        return false;
    }
    const auto* table = *static_cast<void***>(env_);
    using CallStaticBoolean = unsigned char (BIONIC_CALL *)(void*, void*, void*, const void*);
    using ExceptionCheck = unsigned char (BIONIC_CALL *)(void*);
    JValue loop_arguments[3]{};
    loop_arguments[0].value.l = main_looper_;
    loop_arguments[1].value.j = looper_identity_;
    loop_arguments[2].value.i = looper_threshold_override_;
    if (!CancelHostTraversals(error)) return false;
    // loopOnce's threshold controls slow-message logging, not its poll timeout.
    // Keep at most one delayed wake queued so idle animations get another frame
    // without adding one message per input sample. Immediate wakes use what=0.
    if (delayed_message_ && has_message_) {
        const auto invoke = winand::guest::MakeGuestJniFunction<CallStaticBoolean>(table, 39);
        JValue wake[2]{};
        wake[0].value.i = 1;
        wake[1].value.j = 16;
        const auto raised = winand::guest::MakeGuestJniFunction<ExceptionCheck>(table, 228);
        const bool queued = invoke(env_, main_handler_, has_message_, wake) ||
            (!raised(env_) && invoke(env_, main_handler_, delayed_message_, wake));
        if (!queued || raised(env_)) {
            error = raised(env_) ? TakeJavaException(env_) : L"Android rejected the frame wake.";
            return false;
        }
    }
    const bool keep_running = winand::guest::MakeGuestJniFunction<CallStaticBoolean>(table, 119)(
        env_, looper_class_, loop_once_, loop_arguments) != 0;
    if (winand::guest::MakeGuestJniFunction<ExceptionCheck>(table, 228)(env_)) {
        const auto detail = TakeJavaException(env_);
        error = detail.empty() ? L"Android main-Looper dispatch raised a Java exception." : detail;
        return false;
    }
    if (!keep_running) {
        error = L"Android's main Looper has quit.";
        return keep_running;
    }

    // A message can schedule another traversal. Android owns frame timing
    // and animation state, while the host supplies measure/layout/draw.
    return CancelHostTraversals(error) && RunScheduledFrame(error);
}

bool JavaVmSession::CancelHostTraversals(std::wstring& error) const {
    const auto* table = *static_cast<void***>(env_);
    using ExceptionCheck = unsigned char (BIONIC_CALL *)(void*);
    // Manual measure/layout/draw replaces traversal. Let ViewRootImpl cancel
    // its own callback and queue barrier together before dispatching messages.
    if (winand::guest::MakeGuestJniFunction<ExceptionCheck>(table, 228)(env_)) {
        error = TakeJavaException(env_);
        return false;
    }
    std::vector<void*> roots;
    if (RealViewRoots(roots)) {
        using ClassOf = void* (BIONIC_CALL *)(void*, void*);
        using Method = void* (BIONIC_CALL *)(void*, void*, const char*, const char*);
        using Invoke = void (BIONIC_CALL *)(void*, void*, void*, const void*);
        using Delete = void (BIONIC_CALL *)(void*, void*);
        const auto release = winand::guest::MakeGuestJniFunction<Delete>(table, 23);
        auto* type = winand::guest::MakeGuestJniFunction<ClassOf>(table, 31)(env_, roots.front());
        auto* cancel = type ? winand::guest::MakeGuestJniFunction<Method>(table, 33)(
            env_, type, "unscheduleTraversals", "()V") : nullptr;
        if (type) release(env_, type);
        for (auto* root : roots) {
            if (cancel && error.empty())
                winand::guest::MakeGuestJniFunction<Invoke>(table, 63)(env_, root, cancel, nullptr);
            release(env_, root);
            if (winand::guest::MakeGuestJniFunction<ExceptionCheck>(table, 228)(env_))
                error = TakeJavaException(env_);
        }
        if (!cancel || !error.empty()) return false;
    }
    return true;
}

bool JavaVmSession::RunScheduledFrame(std::wstring& error) const {
    const auto* table = *static_cast<void***>(env_);
    using Find = void* (BIONIC_CALL *)(void*, const char*);
    using Lookup = void* (BIONIC_CALL *)(void*, void*, const char*, const char*);
    using Object = void* (BIONIC_CALL *)(void*, void*, void*, const void*);
    using Clock = std::int64_t (BIONIC_CALL *)(void*, void*, void*, const void*);
    using Invoke = void (BIONIC_CALL *)(void*, void*, void*, const void*);
    using Delete = void (BIONIC_CALL *)(void*, void*);
    using Check = unsigned char (BIONIC_CALL *)(void*);
    const auto find = winand::guest::MakeGuestJniFunction<Find>(table, 6);
    const auto method = winand::guest::MakeGuestJniFunction<Lookup>(table, 33);
    const auto static_method = winand::guest::MakeGuestJniFunction<Lookup>(table, 113);
    auto* type = find(env_, "android/view/Choreographer");
    auto* instance = type ? static_method(env_, type, "getInstance", "()Landroid/view/Choreographer;") : nullptr;
    auto* choreographer = instance ? winand::guest::MakeGuestJniFunction<Object>(table, 116)(env_, type, instance, nullptr) : nullptr;
    auto* frame = choreographer ? method(env_, type, "doFrame",
        "(JILandroid/view/DisplayEventReceiver$VsyncEventData;)V") : nullptr;
    auto* data_type = frame ? find(env_, "android/view/DisplayEventReceiver$VsyncEventData") : nullptr;
    auto* init = data_type ? method(env_, data_type, "<init>", "()V") : nullptr;
    auto* data = init ? winand::guest::MakeGuestJniFunction<Object>(table, 30)(env_, data_type, init, nullptr) : nullptr;
    auto* system = data ? find(env_, "java/lang/System") : nullptr;
    auto* clock = system ? static_method(env_, system, "nanoTime", "()J") : nullptr;
    if (clock) {
        JValue args[3]{};
        args[0].value.j = winand::guest::MakeGuestJniFunction<Clock>(table, 134)(env_, system, clock, nullptr);
        args[2].value.l = data;
        if (!winand::guest::MakeGuestJniFunction<Check>(table, 228)(env_))
            winand::guest::MakeGuestJniFunction<Invoke>(table, 63)(env_, choreographer, frame, args);
    }
    for (auto* ref : {system, data, data_type, choreographer, type})
        if (ref) winand::guest::MakeGuestJniFunction<Delete>(table, 23)(env_, ref);
    if (winand::guest::MakeGuestJniFunction<Check>(table, 228)(env_)) {
        error = TakeJavaException(env_);
        return false;
    }
    if (!clock) error = L"Android Choreographer frame dispatch is unavailable.";
    return clock != nullptr;
}

bool JavaVmSession::RealViewRoots(std::vector<void*>& roots) const {
    roots.clear();
    if (!env_) return false;
    const auto* table = *static_cast<void***>(env_);
    using FindClass = void* (BIONIC_CALL *)(void*, const char*);
    using GetStaticMethod = void* (BIONIC_CALL *)(void*, void*, const char*, const char*);
    using CallStaticObject = void* (BIONIC_CALL *)(void*, void*, void*, const void*);
    using GetObjectClass = void* (BIONIC_CALL *)(void*, void*);
    using GetMethod = void* (BIONIC_CALL *)(void*, void*, const char*, const char*);
    using GetField = void* (BIONIC_CALL *)(void*, void*, const char*, const char*);
    using GetObjectField = void* (BIONIC_CALL *)(void*, void*, void*);
    using CallObject = void* (BIONIC_CALL *)(void*, void*, void*, const void*);
    using CallInt = int (BIONIC_CALL *)(void*, void*, void*, const void*);
    using DeleteLocal = void (BIONIC_CALL *)(void*, void*);
    using ExceptionCheck = unsigned char (BIONIC_CALL *)(void*);
    const auto find_class = winand::guest::MakeGuestJniFunction<FindClass>(table, 6);
    const auto get_static_method = winand::guest::MakeGuestJniFunction<GetStaticMethod>(table, 113);
    const auto call_static_object = winand::guest::MakeGuestJniFunction<CallStaticObject>(table, 116);
    const auto get_object_class = winand::guest::MakeGuestJniFunction<GetObjectClass>(table, 31);
    const auto get_method = winand::guest::MakeGuestJniFunction<GetMethod>(table, 33);
    const auto get_field = winand::guest::MakeGuestJniFunction<GetField>(table, 94);
    const auto get_object_field = winand::guest::MakeGuestJniFunction<GetObjectField>(table, 95);
    const auto call_object = winand::guest::MakeGuestJniFunction<CallObject>(table, 36);
    const auto call_int = winand::guest::MakeGuestJniFunction<CallInt>(table, 51);
    const auto delete_local = winand::guest::MakeGuestJniFunction<DeleteLocal>(table, 23);
    const auto exception_check = winand::guest::MakeGuestJniFunction<ExceptionCheck>(table, 228);
    const auto clear_exception = winand::guest::MakeGuestJniFunction<void (BIONIC_CALL *)(void*)>(table, 17);

    void* list = nullptr;
    void* global_class = find_class(env_, "android/view/WindowManagerGlobal");
    auto* get_instance = global_class
        ? get_static_method(env_, global_class, "getInstance",
                            "()Landroid/view/WindowManagerGlobal;")
        : nullptr;
    void* global = get_instance
        ? call_static_object(env_, global_class, get_instance, nullptr)
        : nullptr;
    if (global_class) delete_local(env_, global_class);
    if (!global || exception_check(env_)) {
        if (exception_check(env_)) clear_exception(env_);
        if (global) delete_local(env_, global);
        return false;
    }
    void* global_instance_class = get_object_class(env_, global);
    auto* roots_field = global_instance_class
        ? get_field(env_, global_instance_class, "mRoots",
                    "Ljava/util/ArrayList;")
        : nullptr;
    if (global_instance_class) delete_local(env_, global_instance_class);
    list = roots_field ? get_object_field(env_, global, roots_field) : nullptr;
    delete_local(env_, global);
    if (!list || exception_check(env_)) {
        if (exception_check(env_)) clear_exception(env_);
        if (list) delete_local(env_, list);
        return false;
    }
    void* list_class = get_object_class(env_, list);
    auto* size_method = list_class ? get_method(env_, list_class, "size", "()I") : nullptr;
    auto* get_method_for_list = list_class
        ? get_method(env_, list_class, "get", "(I)Ljava/lang/Object;")
        : nullptr;
    if (list_class) delete_local(env_, list_class);
    if (!size_method || !get_method_for_list || exception_check(env_)) {
        if (exception_check(env_)) clear_exception(env_);
        delete_local(env_, list);
        return false;
    }
    const int count = call_int(env_, list, size_method, nullptr);
    if (!exception_check(env_) && count > 0 && count <= 64) {
        for (int index = 0; index < count; ++index) {
            JValue index_argument{};
            index_argument.value.i = index;
            void* root = call_object(env_, list, get_method_for_list, &index_argument);
            if (root && !exception_check(env_)) roots.push_back(root);
            else if (exception_check(env_)) clear_exception(env_);
        }
    }
    if (exception_check(env_)) clear_exception(env_);
    delete_local(env_, list);
    return !roots.empty();
}

bool JavaVmSession::ReadChoreographerFrameTimeNanos(
    std::int64_t& frame_time_nanos, std::wstring& error) const {
    frame_time_nanos = 0;
    error.clear();
    if (!env_) {
        error = L"Android has no JNI environment for Choreographer diagnostics.";
        return false;
    }
    const auto* table = *static_cast<void***>(env_);
    using FindClass = void* (BIONIC_CALL *)(void*, const char*);
    using GetStaticMethod = void* (BIONIC_CALL *)(void*, void*, const char*, const char*);
    using CallStaticObject = void* (BIONIC_CALL *)(void*, void*, void*, const void*);
    using GetObjectClass = void* (BIONIC_CALL *)(void*, void*);
    using GetMethod = void* (BIONIC_CALL *)(void*, void*, const char*, const char*);
    using CallLong = std::int64_t (BIONIC_CALL *)(void*, void*, void*, const void*);
    using DeleteLocal = void (BIONIC_CALL *)(void*, void*);
    using ExceptionCheck = unsigned char (BIONIC_CALL *)(void*);
    const auto find_class = winand::guest::MakeGuestJniFunction<FindClass>(table, 6);
    const auto get_static_method = winand::guest::MakeGuestJniFunction<GetStaticMethod>(table, 113);
    const auto call_static_object = winand::guest::MakeGuestJniFunction<CallStaticObject>(table, 116);
    const auto get_object_class = winand::guest::MakeGuestJniFunction<GetObjectClass>(table, 31);
    const auto get_method = winand::guest::MakeGuestJniFunction<GetMethod>(table, 33);
    // JNI table slot 54 is CallLongMethodA; slot 55 is CallFloatMethod.
    const auto call_long = winand::guest::MakeGuestJniFunction<CallLong>(table, 54);
    const auto delete_local = winand::guest::MakeGuestJniFunction<DeleteLocal>(table, 23);
    const auto exception_check = winand::guest::MakeGuestJniFunction<ExceptionCheck>(table, 228);
    auto* choreographer_class = find_class(env_, "android/view/Choreographer");
    auto* get_instance = choreographer_class ? get_static_method(env_, choreographer_class,
        "getInstance", "()Landroid/view/Choreographer;") : nullptr;
    auto* choreographer = get_instance
        ? call_static_object(env_, choreographer_class, get_instance, nullptr) : nullptr;
    auto* instance_class = choreographer ? get_object_class(env_, choreographer) : nullptr;
    auto* get_last_frame_time = instance_class ? get_method(env_, instance_class,
        "getLastFrameTimeNanos", "()J") : nullptr;
    const bool failed = !choreographer_class || !get_instance || !choreographer ||
        !instance_class || !get_last_frame_time || exception_check(env_);
    if (!failed) frame_time_nanos = call_long(env_, choreographer, get_last_frame_time, nullptr);
    const bool raised = exception_check(env_) != 0;
    if (failed || raised) {
        error = TakeJavaException(env_);
        if (error.empty())
            error = L"Android Choreographer does not expose its last frame timestamp.";
    }
    if (instance_class) delete_local(env_, instance_class);
    if (choreographer) delete_local(env_, choreographer);
    if (choreographer_class) delete_local(env_, choreographer_class);
    return !failed && !raised;
}

bool JavaVmSession::WakeMainLooper(std::wstring& error) const {
    error.clear();
    if (!vm_ || !main_handler_ || !enqueue_message_) {
        error = L"Android main Looper wake integration is unavailable.";
        return false;
    }
    const winand::GuestFsScope fs;
    const winand::GuestGsTranslationScope gs;
    if (!fs.active()) {
        error = L"The guest FS context is unavailable for waking Android's main Looper.";
        return false;
    }

    const auto* vm_table = *static_cast<void***>(vm_);
    using GetEnv = int (BIONIC_CALL *)(void*, void**, int);
    using AttachCurrentThread = int (BIONIC_CALL *)(void*, void**, void*);
    using DetachCurrentThread = int (BIONIC_CALL *)(void*);
    constexpr int jni_version_1_6 = 0x00010006;
    constexpr int jni_e_detached = -2;
    void* current_env = nullptr;
    const int env_status = winand::guest::MakeGuestJniFunction<GetEnv>(vm_table, 6)(
        vm_, &current_env, jni_version_1_6);
    bool attached_here = false;
    if (env_status == jni_e_detached) {
        const int attach_status = winand::guest::MakeGuestJniFunction<AttachCurrentThread>(vm_table, 4)(
            vm_, &current_env, nullptr);
        if (attach_status != 0 || !current_env) {
            error = L"The host wake thread could not attach to Android's JavaVM.";
            return false;
        }
        attached_here = true;
    } else if (env_status != 0 || !current_env) {
        error = L"The host wake thread could not acquire Android's JNIEnv.";
        return false;
    }

    bool success = false;
    const auto* table = *static_cast<void***>(current_env);
    using CallBoolean = unsigned char (BIONIC_CALL *)(void*, void*, void*, const void*);
    using ExceptionCheck = unsigned char (BIONIC_CALL *)(void*);
    JValue message_arguments[1]{};
    message_arguments[0].value.i = 0;
    const bool queued = winand::guest::MakeGuestJniFunction<CallBoolean>(table, 39)(
        current_env, main_handler_, enqueue_message_, message_arguments) != 0;
    if (winand::guest::MakeGuestJniFunction<ExceptionCheck>(table, 228)(current_env)) {
        const auto detail = TakeJavaException(current_env);
        error = detail.empty() ? L"Waking Android's main Looper raised a Java exception." : detail;
    } else if (!queued) {
        error = L"Android's main MessageQueue rejected the host wake message.";
    } else {
        success = true;
    }

    if (attached_here) {
        const int detach_status = winand::guest::MakeGuestJniFunction<DetachCurrentThread>(vm_table, 5)(vm_);
        if (detach_status != 0) {
            error = L"The host wake thread could not detach from Android's JavaVM.";
            success = false;
        }
    }
    return success;
}

int JavaVmSession::Destroy() noexcept {
    try {
        if (!vm_ || destroy_attempted_) return destroy_result_;
        if (!destroy_) return ERROR_INVALID_FUNCTION;
        const winand::GuestFsScope fs;
        const winand::GuestGsTranslationScope gs;
        if (!fs.active()) return ERROR_NOT_SUPPORTED;

        // JNIEnv is thread-local. The session is normally stopped on the thread
        // that created ART, but the host window and engine callbacks can change
        // which thread owns teardown. Always reacquire the current thread's
        // environment before touching any retained references.
        const auto* vm_table = *static_cast<void***>(vm_);
        using GetEnv = int (BIONIC_CALL *)(void*, void**, int);
        using AttachCurrentThread = int (BIONIC_CALL *)(void*, void**, void*);
        constexpr int jni_version_1_6 = 0x00010006;
        constexpr int jni_e_detached = -2;
        void* current_env = nullptr;
        const int env_status = winand::guest::MakeGuestJniFunction<GetEnv>(vm_table, 6)(
            vm_, &current_env, jni_version_1_6);
        if (env_status == jni_e_detached) {
            const int attach_status = winand::guest::MakeGuestJniFunction<AttachCurrentThread>(vm_table, 4)(
                vm_, &current_env, nullptr);
            if (attach_status != 0 || !current_env) return attach_status ? attach_status : ERROR_INVALID_HANDLE;
        } else if (env_status != 0 || !current_env) {
            return env_status ? env_status : ERROR_INVALID_HANDLE;
        }
        env_ = current_env;

        DeleteGlobalReference(activity_thread_);
        DeleteGlobalReference(system_context_);
        DeleteGlobalReference(app_class_loader_);
        DeleteGlobalReference(launcher_activity_);
        DeleteGlobalReference(main_looper_);
        DeleteGlobalReference(main_handler_);
        DeleteGlobalReference(looper_class_);
        activity_thread_ = nullptr;
        system_context_ = nullptr;
        app_class_loader_ = nullptr;
        launcher_activity_ = nullptr;
        main_looper_ = nullptr;
        main_handler_ = nullptr;
        looper_class_ = nullptr;
        loop_once_ = nullptr;
        enqueue_message_ = nullptr;
        delayed_message_ = nullptr;
        has_message_ = nullptr;
        // DestroyJavaVM may have partially torn ART down even when it reports an
        // error. Never call it a second time from the session destructor.
        destroy_attempted_ = true;
        if (!winand_invoke_guest_callback(destroy_, destroy_result_, vm_))
            destroy_result_ = ERROR_INVALID_FUNCTION;
        if (android_runtime_vm_slot_ && *android_runtime_vm_slot_ == vm_)
            *android_runtime_vm_slot_ = nullptr;
        android_runtime_vm_slot_ = nullptr;
        if (destroy_result_ == 0) {
            vm_ = nullptr;
            env_ = nullptr;
            destroy_ = nullptr;
        }
        return destroy_result_;
    } catch (...) {
        return ERROR_UNHANDLED_EXCEPTION;
    }
}

std::optional<std::string> BuildArtBootClassPath(
    const std::filesystem::path& system, bool include_framework, std::wstring& error) {
    error.clear();
    std::string boot = "-Xbootclasspath:";
    for (const wchar_t* jar : {L"apex/com.android.art/javalib/core-oj.jar",
                               L"apex/com.android.art/javalib/core-libart.jar",
                               L"apex/com.android.art/javalib/okhttp.jar",
                               L"apex/com.android.art/javalib/bouncycastle.jar",
                               L"apex/com.android.art/javalib/apache-xml.jar",
                               L"apex/com.android.i18n/javalib/core-icu4j.jar"}) {
        const std::filesystem::path relative(jar);
        if (!std::filesystem::is_regular_file(system / relative)) {
            error = L"ART VM startup is missing " + relative.wstring();
            return std::nullopt;
        }
        if (!boot.ends_with(':')) boot += ':';
        boot += "/" + winand::encode_text(relative.generic_wstring(), winand::Encoding::Utf8);
    }
    if (include_framework) {
        for (const wchar_t* jar : {L"apex/com.android.conscrypt/javalib/conscrypt.jar",
                                   L"framework/framework.jar", L"framework/framework-graphics.jar",
                                   L"framework/framework-location.jar", L"framework/ext.jar",
                                   L"framework/telephony-common.jar", L"framework/voip-common.jar",
                                   L"framework/ims-common.jar",
                                   L"framework/framework-ondeviceintelligence-platform.jar"}) {
            const std::filesystem::path relative(jar);
            if (!std::filesystem::is_regular_file(system / relative)) {
                error = L"ART framework startup is missing " + relative.wstring();
                return std::nullopt;
            }
            boot += relative.begin()->wstring() == L"apex" ? ":/" : ":/system/";
            boot += winand::encode_text(relative.generic_wstring(), winand::Encoding::Utf8);
        }
        constexpr std::string_view module_jars[] = {
            "/apex/com.android.adservices/javalib/framework-adservices.jar",
            "/apex/com.android.adservices/javalib/framework-sdksandbox.jar",
            "/apex/com.android.appsearch/javalib/framework-appsearch.jar",
            "/apex/com.android.bt/javalib/framework-bluetooth.jar",
            "/apex/com.android.configinfrastructure/javalib/framework-configinfrastructure.jar",
            "/apex/com.android.conscrypt/javalib/framework-conscrypt-nsc.jar",
            "/apex/com.android.crashrecovery/javalib/framework-crashrecovery.jar",
            "/apex/com.android.devicelock/javalib/framework-devicelock.jar",
            "/apex/com.android.healthfitness/javalib/framework-healthfitness.jar",
            "/apex/com.android.ipsec/javalib/android.net.ipsec.ike.jar",
            "/apex/com.android.media/javalib/updatable-media.jar",
            "/apex/com.android.mediaprovider/javalib/framework-mediaprovider.jar",
            "/apex/com.android.mediaprovider/javalib/framework-pdf.jar",
            "/apex/com.android.mediaprovider/javalib/framework-pdf-v.jar",
            "/apex/com.android.mediaprovider/javalib/framework-photopicker.jar",
            "/apex/com.android.nfcservices/javalib/framework-nfc.jar",
            "/apex/com.android.npumanager/javalib/framework-npumanager.jar",
            "/apex/com.android.ondevicepersonalization/javalib/framework-ondevicepersonalization.jar",
            "/apex/com.android.os.statsd/javalib/framework-statsd.jar",
            "/apex/com.android.permission/javalib/framework-permission.jar",
            "/apex/com.android.permission/javalib/framework-permission-s.jar",
            "/apex/com.android.profiling/javalib/framework-anomaly-detector.jar",
            "/apex/com.android.profiling/javalib/framework-profiling.jar",
            "/apex/com.android.scheduling/javalib/framework-scheduling.jar",
            "/apex/com.android.sdkext/javalib/framework-sdkextensions.jar",
            "/apex/com.android.telephonycore/javalib/framework-telecom.jar",
            "/apex/com.android.telephonycore/javalib/framework-telephony.jar",
            "/apex/com.android.tethering/javalib/framework-connectivity.jar",
            "/apex/com.android.tethering/javalib/framework-connectivity-b.jar",
            "/apex/com.android.tethering/javalib/framework-connectivity-t.jar",
            "/apex/com.android.tethering/javalib/framework-tethering.jar",
            "/apex/com.android.uprobestats/javalib/framework-uprobestats.jar",
            "/apex/com.android.uwb/javalib/framework-ranging.jar",
            "/apex/com.android.uwb/javalib/framework-uwb.jar",
            "/apex/com.android.virt/javalib/framework-virtualization.jar",
            "/apex/com.android.webapp/javalib/framework-webapp.jar",
            "/apex/com.android.wifi/javalib/framework-wifi.jar",
        };
        for (const auto jar : module_jars) {
            if (!std::filesystem::is_regular_file(system / winand::decode_text(jar.substr(1))))
                continue;
            boot += ':';
            boot += jar;
        }
    }
    return boot;
}

std::wstring StartJavaVm(const std::filesystem::path& system, void* entry,
                         void* register_framework, void** android_runtime_vm_slot,
                         const AppStartup* app, bool isolated_hwui,
                         std::unique_ptr<JavaVmSession>& session,
                         bool& system_context_created, bool& activity_resumed) {
    session.reset();
    system_context_created = false;
    activity_resumed = false;
    if (!android_runtime_vm_slot)
        return L"AndroidRuntime's JavaVM slot is unavailable in libandroid_runtime.so.";
    if (app) {
        std::wstring directory_error;
        if (!PrepareAppDataDirectories(app->data_directory, directory_error)) return directory_error;
    }
    std::wstring boot_error;
    auto boot_option = BuildArtBootClassPath(system, register_framework != nullptr, boot_error);
    if (!boot_option) return boot_error;
    auto& boot = *boot_option;
    char no_image_compilation[] = "-Xnoimage-dex2oat";
    // The staged Android boot image has not been translated for Windows yet.
    // Keep platform classes in the interpreter even when an app ODEX is
    // prepared and loaded; executing the unmodified boot image crashes while
    // constructing the initial system ContextImpl.
    std::vector<JavaVmOption> options{{boot.data(), nullptr}, {no_image_compilation, nullptr}};
    wchar_t verbose_art_oat[2]{};
    char verbose_art[] = "-verbose:oat,class";
    if (::GetEnvironmentVariableW(L"WINAND_ART_VERBOSE_OAT", verbose_art_oat,
            static_cast<DWORD>(std::size(verbose_art_oat))) == 1 && verbose_art_oat[0] == L'1') {
        options.push_back({verbose_art, nullptr});
        std::fprintf(stderr, "[WinAnd ART] ART OAT and class-linker verbose logging enabled.\n");
    }
    wchar_t verbose_art_jit[2]{};
    char verbose_jit[] = "-verbose:jit";
    if (::GetEnvironmentVariableW(L"WINAND_ART_VERBOSE_JIT", verbose_art_jit,
            static_cast<DWORD>(std::size(verbose_art_jit))) == 1 && verbose_art_jit[0] == L'1') {
        options.push_back({verbose_jit, nullptr});
        std::fprintf(stderr, "[WinAnd ART] ART JIT verbose logging enabled.\n");
    }
    char interpreted[] = "-Xint";
    char app_jit[] = "-Xusejit:true";
    // Give a contended class initializer time to release its thin lock before
    // ART suspends the owner for inflation. Each retry checks for suspension
    // and yields. Windows SwitchToThread can return immediately.
    char thin_lock_spins[] = "-XX:MaxSpinsBeforeThinLockInflation=8192";
    std::string jit_threshold_option;
    std::string jit_warmup_threshold_option;
    if (app && app->jit_compilation) {
        options.push_back({app_jit, nullptr});
        options.push_back({thin_lock_spins, nullptr});
        if (app->jit_threshold) {
            jit_threshold_option = "-Xjitthreshold:" + std::to_string(*app->jit_threshold);
            options.push_back({jit_threshold_option.data(), nullptr});
            // ART's JIT optimize threshold can be lowered independently from
            // its warmup threshold. Match it here so test/tuning values also
            // schedule compilation instead of only gathering profiles.
            jit_warmup_threshold_option =
                "-Xjitwarmupthreshold:" + std::to_string(*app->jit_threshold);
            options.push_back({jit_warmup_threshold_option.data(), nullptr});
        }
        // Diagnostic overrides: separate warmup/optimize thresholds without
        // rebuilding the packaged app config (e.g. baseline-only JIT).
        {
            wchar_t value[16]{};
            if (::GetEnvironmentVariableW(L"WINAND_JIT_WARMUP_THRESHOLD", value,
                                          static_cast<DWORD>(std::size(value))) > 0) {
                const auto parsed = std::wcstoul(value, nullptr, 10);
                if (parsed <= 65535) {
                    jit_warmup_threshold_option =
                        "-Xjitwarmupthreshold:" + std::to_string(parsed);
                    options.push_back({jit_warmup_threshold_option.data(), nullptr});
                }
            }
            if (::GetEnvironmentVariableW(L"WINAND_JIT_OPTIMIZE_THRESHOLD", value,
                                          static_cast<DWORD>(std::size(value))) > 0) {
                const auto parsed = std::wcstoul(value, nullptr, 10);
                if (parsed <= 65535) {
                    jit_threshold_option =
                        "-Xjitthreshold:" + std::to_string(parsed);
                    options.push_back({jit_threshold_option.data(), nullptr});
                }
            }
        }
    } else {
        options.push_back({interpreted, nullptr});
    }
    std::string gc_collector_option;
    if (app && app->gc_collector) {
        gc_collector_option = *app->gc_collector == AppGcCollector::cmc
            ? "-Xgc:CMC" : "-Xgc:CC";
        options.push_back({gc_collector_option.data(), nullptr});
    }
    std::string parallel_gc_threads;
    if (app && app->parallel_gc_threads) {
        parallel_gc_threads = "-XX:ParallelGCThreads=" +
            std::to_string(*app->parallel_gc_threads);
        options.push_back({parallel_gc_threads.data(), nullptr});
    }
    // The debugger owns the listener. ART only makes an outbound loopback connection.
    char jdwp_endpoint[32]{};
    const DWORD endpoint_size = ::GetEnvironmentVariableA("WINAND_ART_JDWP_CONNECT", jdwp_endpoint, std::size(jdwp_endpoint));
    std::string jvmti = "-Xplugin:libopenjdkjvmti.so";
    std::string agent;
    if (endpoint_size) {
        if (endpoint_size >= std::size(jdwp_endpoint)) return L"Invalid ART debugger endpoint.";
        const std::string_view endpoint(jdwp_endpoint, endpoint_size);
        constexpr std::string_view prefix = "127.0.0.1:";
        if (!endpoint.starts_with(prefix)) return L"ART debugger endpoint must use IPv4 loopback.";
        const auto port_text = endpoint.substr(prefix.size());
        unsigned port = 0;
        const auto parsed = std::from_chars(port_text.data(), port_text.data() + port_text.size(), port);
        if (parsed.ec != std::errc{} || parsed.ptr != port_text.data() + port_text.size() || !port || port > 65535)
            return L"Invalid ART debugger port.";
        agent = "-agentpath:libjdwp.so=transport=dt_socket,server=n,suspend=y,address=" + std::string(endpoint);
        options.push_back({jvmti.data(), nullptr});
        options.push_back({agent.data(), nullptr});
    }
    JavaVmArguments args{0x00010006, static_cast<int>(options.size()), options.data(), 0};
    using Create = int (BIONIC_CALL *)(void**, void**, JavaVmArguments*);
    const winand::GuestFsScope tls;
    if (!tls.active()) return L"ART VM startup could not install guest FS TLS.";
    void* vm = nullptr;
    void* env = nullptr;
    const auto start = ::GetTickCount64();
    const int result = winand::guest::InvokeGuestCodeEntry(
        reinterpret_cast<Create>(entry), &vm, &env, &args);
    std::fprintf(stderr, "[WinAnd ART] JNI_CreateJavaVM: %llu ms\n", static_cast<unsigned long long>(::GetTickCount64() - start));
    std::fflush(stderr);
    if (result != 0 || !vm || !env)
        return L"ART JNI_CreateJavaVM returned " + std::to_wstring(result) + L".";
    const auto* functions = *static_cast<void***>(vm);
    session = std::make_unique<JavaVmSession>(vm, env,
        reinterpret_cast<JavaVmSession::DestroyFunction>(functions[3]),
        android_runtime_vm_slot);
    char jit_trace_value[2]{};
    const bool trace_jit = ::GetEnvironmentVariableA("WINAND_ART_VERBOSE_JIT", jit_trace_value,
        static_cast<DWORD>(std::size(jit_trace_value))) == 1 && jit_trace_value[0] == '1';
    std::wstring registration_result;
    if (register_framework) {
        if (trace_jit) {
            std::fprintf(stderr, "[WinAnd ART] registerFrameworkNatives begin\n");
            std::fflush(stderr);
        }
        using Register = int (BIONIC_CALL *)(void*);
        const auto registration_start = ::GetTickCount64();
        const int registered = winand::guest::InvokeGuestCodeEntry(
            reinterpret_cast<Register>(register_framework), env);
        std::fprintf(stderr, "[WinAnd ART] registerFrameworkNatives: %llu ms\n", static_cast<unsigned long long>(::GetTickCount64() - registration_start));
        std::fflush(stderr);
        registration_result = L" registerFrameworkNatives returned " + std::to_wstring(registered) + L".";
        if (registered == 0) {
            if (isolated_hwui) {
                const auto isolated_result = SetHwuiIsolatedProcess(env);
                if (!isolated_result.empty()) return isolated_result;
                registration_result += L" HWUI configured for WinAnd's host display and vsync.";
            }
            std::wstring typeface_result;
            std::uint64_t typeface_elapsed = 0;
            std::jthread typeface_worker;
            if (app) {
                try {
                        typeface_worker = std::jthread([&] {
                            const auto typeface_start = ::GetTickCount64();
                            typeface_result = InitializeSystemTypefacesOnAttachedThread(*session);
                            typeface_elapsed = ::GetTickCount64() - typeface_start;
                        });
                } catch (...) {
                    const auto typeface_start = ::GetTickCount64();
                    typeface_result = InitializeSystemTypefacesOnAttachedThread(*session);
                    typeface_elapsed = ::GetTickCount64() - typeface_start;
                }
            }
            const auto main_start = ::GetTickCount64();
            if (trace_jit) {
                std::fprintf(stderr, "[WinAnd ART] InitializeMainThread begin\n");
                std::fflush(stderr);
            }
            registration_result += InitializeMainThread(*session, system_context_created);
            std::fprintf(stderr, "[WinAnd ART] InitializeMainThread: %llu ms\n", static_cast<unsigned long long>(::GetTickCount64() - main_start));
            std::fflush(stderr);
            if (typeface_worker.joinable()) {
                typeface_worker.join();
                std::fprintf(stderr, "[WinAnd ART] System typefaces: %llu ms (parallel)\n",
                    static_cast<unsigned long long>(typeface_elapsed));
                std::fflush(stderr);
                if (!typeface_result.empty()) registration_result += L" " + typeface_result;
            }
            if (system_context_created && app) {
                const auto app_start = ::GetTickCount64();
                if (trace_jit) {
                    std::fprintf(stderr, "[WinAnd ART] LoadLauncherClass begin\n");
                    std::fflush(stderr);
                }
                registration_result += LoadLauncherClass(*session, *app, activity_resumed);
                std::fprintf(stderr, "[WinAnd ART] LoadLauncherClass: %llu ms\n",
                    static_cast<unsigned long long>(::GetTickCount64() - app_start));
                std::fflush(stderr);
            }
        }
    }
    return L"ART JNI_CreateJavaVM succeeded." + registration_result;
}

} // namespace winand::runtime
