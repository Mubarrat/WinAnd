#include <windows.h>
#include "art_vm_startup.h"

#include "encoding.h"
#include "libc/tls.h"

#include <cstdio>
#include <charconv>
#include <fstream>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace winand::runtime {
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

static_assert(sizeof(JavaVmOption) == 16 && sizeof(JavaVmArguments) == 24);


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
    const auto clear = reinterpret_cast<Clear>(table[17]);
    const auto delete_ref = reinterpret_cast<DeleteRef>(table[23]);
    auto* exception = reinterpret_cast<GetException>(table[15])(env);
    clear(env);
    if (!exception) return {};

    const auto call = reinterpret_cast<CallObject>(table[36]);
    const auto get_method = reinterpret_cast<GetMethod>(table[33]);
    std::wstring detail;
    // Bound the walk in case a throwable has a cyclic cause chain.
    for (unsigned depth = 0; exception && depth < 8; ++depth) {
        auto* type = reinterpret_cast<GetClass>(table[31])(env, exception);
        auto* to_string = type ? get_method(env, type, "toString", "()Ljava/lang/String;") : nullptr;
        auto* text = to_string ? call(env, exception, to_string, nullptr) : nullptr;
        const auto* chars = text ? reinterpret_cast<GetChars>(table[169])(env, text, nullptr) : nullptr;
        if (chars) {
            if (!detail.empty()) detail += L"; caused by ";
            detail += winand::decode_text(chars);
            reinterpret_cast<ReleaseChars>(table[170])(env, text, chars);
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
    return detail;
}

std::wstring InitializeMainThread(JavaVmSession& session, bool& system_context_created) {
    void* env = session.env();
    system_context_created = false;
    const auto* table = *static_cast<void***>(env);
    using FindClass = void* (BIONIC_CALL *)(void*, const char*);
    using GetMethod = void* (BIONIC_CALL *)(void*, void*, const char*, const char*);
    using CallVoid = void (BIONIC_CALL *)(void*, void*, void*, const void*);
    using CallObject = void* (BIONIC_CALL *)(void*, void*, void*, const void*);
    using IsSameObject = unsigned char (BIONIC_CALL *)(void*, void*, void*);
    using ExceptionCheck = unsigned char (BIONIC_CALL *)(void*);
    using ExceptionAction = void (BIONIC_CALL *)(void*);
    const auto get_method = reinterpret_cast<GetMethod>(table[113]);
    const auto has_exception = reinterpret_cast<ExceptionCheck>(table[228]);
    auto* looper = reinterpret_cast<FindClass>(table[6])(env, "android/os/Looper");
    auto* prepare = looper ? get_method(env, looper, "prepareMainLooper", "()V") : nullptr;
    if (prepare) reinterpret_cast<CallVoid>(table[143])(env, looper, prepare, nullptr);

    constexpr auto signature = "()Landroid/os/Looper;";
    auto* get_main = prepare && !has_exception(env)
        ? get_method(env, looper, "getMainLooper", signature) : nullptr;
    auto* get_current = get_main ? get_method(env, looper, "myLooper", signature) : nullptr;
    const auto call = reinterpret_cast<CallObject>(table[116]);
    auto* main = get_current ? call(env, looper, get_main, nullptr) : nullptr;
    auto* current = main && !has_exception(env) ? call(env, looper, get_current, nullptr) : nullptr;
    if (has_exception(env)) {
        reinterpret_cast<ExceptionAction>(table[16])(env);
        reinterpret_cast<ExceptionAction>(table[17])(env);
        return L" Android main Looper initialization raised a Java exception.";
    }
    if (!current || !reinterpret_cast<IsSameObject>(table[24])(env, main, current))
        return L" Android main Looper is unavailable on the launch thread.";
    std::wstring result = L" Android main Looper prepared on the launch thread.";
    using NewObject = void* (BIONIC_CALL *)(void*, void*, void*, const void*);
    const auto find_class = reinterpret_cast<FindClass>(table[6]);
    const auto get_instance_method = reinterpret_cast<GetMethod>(table[33]);
    auto* activity_thread = find_class(env, "android/app/ActivityThread");
    auto* constructor = activity_thread ? get_instance_method(env, activity_thread, "<init>", "()V") : nullptr;
    auto* instance = constructor
        ? reinterpret_cast<NewObject>(table[30])(env, activity_thread, constructor, nullptr) : nullptr;
    if (has_exception(env)) {
        reinterpret_cast<ExceptionAction>(table[16])(env);
        reinterpret_cast<ExceptionAction>(table[17])(env);
        return result + L" ActivityThread construction raised a Java exception.";
    }
    if (!instance) return result + L" ActivityThread construction failed.";
    result += L" ActivityThread constructed.";
    auto* get_context = get_instance_method(env, activity_thread, "getSystemContext", "()Landroid/app/ContextImpl;");
    auto* context = get_context
        ? reinterpret_cast<CallObject>(table[36])(env, instance, get_context, nullptr) : nullptr;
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

} // namespace

JavaVmSession::JavaVmSession(void* vm, void* env, DestroyFunction destroy) noexcept
    : vm_(vm), env_(env), destroy_(destroy) {}

JavaVmSession::~JavaVmSession() {
    Destroy();
}

void* JavaVmSession::NewGlobalReference(void* local_reference) const noexcept {
    if (!env_ || !local_reference) return nullptr;
    const auto* table = *static_cast<void***>(env_);
    using NewGlobal = void* (BIONIC_CALL *)(void*, void*);
    return reinterpret_cast<NewGlobal>(table[21])(env_, local_reference);
}

void JavaVmSession::DeleteGlobalReference(void* global_reference) const noexcept {
    if (!env_ || !global_reference) return;
    const auto* table = *static_cast<void***>(env_);
    using DeleteGlobal = void (BIONIC_CALL *)(void*, void*);
    reinterpret_cast<DeleteGlobal>(table[22])(env_, global_reference);
}

void JavaVmSession::SetActivityObjects(void* activity_thread, void* system_context) noexcept {
    activity_thread_ = activity_thread;
    system_context_ = system_context;
}

int JavaVmSession::Destroy() noexcept {
    if (!vm_) return 0;
    if (!destroy_) return ERROR_INVALID_FUNCTION;
    const winand::GuestFsScope fs;
    const winand::GuestGsTranslationScope gs;
    if (!fs.active()) return ERROR_NOT_SUPPORTED;
    DeleteGlobalReference(activity_thread_);
    DeleteGlobalReference(system_context_);
    activity_thread_ = nullptr;
    system_context_ = nullptr;
    const int result = destroy_(vm_);
    if (result == 0) {
        vm_ = nullptr;
        env_ = nullptr;
        destroy_ = nullptr;
    }
    return result;
}

std::wstring StartJavaVm(const std::filesystem::path& system, void* entry,
                         void* register_framework, std::unique_ptr<JavaVmSession>& session,
                         bool& system_context_created) {
    session.reset();
    system_context_created = false;
    std::string boot = "-Xbootclasspath:";
    for (const wchar_t* jar : {L"apex/com.android.art/javalib/core-oj.jar",
                               L"apex/com.android.art/javalib/core-libart.jar",
                               L"apex/com.android.art/javalib/okhttp.jar",
                               L"apex/com.android.art/javalib/bouncycastle.jar",
                               L"apex/com.android.art/javalib/apache-xml.jar",
                               L"apex/com.android.i18n/javalib/core-icu4j.jar"}) {
        const std::filesystem::path relative(jar);
        if (!std::filesystem::is_regular_file(system / relative))
            return L"ART VM startup is missing " + relative.wstring();
        if (!boot.ends_with(':')) boot += ':';
        boot += "/" + winand::encode_text(relative.generic_wstring(), winand::Encoding::Utf8);
    }
    if (register_framework) {
        for (const wchar_t* jar : {L"apex/com.android.conscrypt/javalib/conscrypt.jar",
                                   L"framework/framework.jar", L"framework/framework-graphics.jar",
                                   L"framework/framework-location.jar", L"framework/ext.jar",
                                   L"framework/telephony-common.jar", L"framework/voip-common.jar",
                                   L"framework/ims-common.jar",
                                   L"framework/framework-ondeviceintelligence-platform.jar"}) {
            const std::filesystem::path relative(jar);
            if (!std::filesystem::is_regular_file(system / relative))
                return L"ART framework startup is missing " + relative.wstring() + L".";
            boot += relative.begin()->wstring() == L"apex" ? ":/" : ":/system/";
            boot += winand::encode_text(relative.generic_wstring(), winand::Encoding::Utf8);
        }
    }
    if (register_framework) {
        // Framework module boot JARs from the staged Android 17 image.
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
    char interpreted[] = "-Xint";
    char no_image_compilation[] = "-Xnoimage-dex2oat";
    std::vector<JavaVmOption> options{{boot.data(), nullptr}, {interpreted, nullptr},
                                      {no_image_compilation, nullptr}};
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
    const int result = reinterpret_cast<Create>(entry)(&vm, &env, &args);
    std::fprintf(stderr, "[WinAnd ART] JNI_CreateJavaVM: %llu ms\n", static_cast<unsigned long long>(::GetTickCount64() - start));
    std::fflush(stderr);
    if (result != 0 || !vm || !env)
        return L"ART JNI_CreateJavaVM returned " + std::to_wstring(result) + L".";
    const auto* functions = *static_cast<void***>(vm);
    session = std::make_unique<JavaVmSession>(vm, env,
        reinterpret_cast<JavaVmSession::DestroyFunction>(functions[3]));
    std::wstring registration_result;
    if (register_framework) {
        using Register = int (BIONIC_CALL *)(void*);
        const auto registration_start = ::GetTickCount64();
        const int registered = reinterpret_cast<Register>(register_framework)(env);
        std::fprintf(stderr, "[WinAnd ART] registerFrameworkNatives: %llu ms\n", static_cast<unsigned long long>(::GetTickCount64() - registration_start));
        std::fflush(stderr);
        registration_result = L" registerFrameworkNatives returned " + std::to_wstring(registered) + L".";
        if (registered == 0) {
            const auto main_start = ::GetTickCount64();
            registration_result += InitializeMainThread(*session, system_context_created);
            std::fprintf(stderr, "[WinAnd ART] InitializeMainThread: %llu ms\n", static_cast<unsigned long long>(::GetTickCount64() - main_start));
            std::fflush(stderr);
        }
    }
    return L"ART JNI_CreateJavaVM succeeded." + registration_result;
}

} // namespace winand::runtime
