#include "art_vm_probe.h"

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


std::wstring ProbeDexMethod(void* env) {
    const auto* table = *static_cast<void***>(env);
    // These indexes are defined by the JNI native interface table.
    using FindClass = void* (BIONIC_CALL *)(void*, const char*);
    using GetMethod = void* (BIONIC_CALL *)(void*, void*, const char*, const char*);
    using CallInt = int32_t (BIONIC_CALL *)(void*, void*, void*, const void*);
    using ExceptionCheck = unsigned char (BIONIC_CALL *)(void*);
    using ExceptionAction = void (BIONIC_CALL *)(void*);
    auto* type = reinterpret_cast<FindClass>(table[6])(env, "winand/probe/DexProbe");
    auto* method = type ? reinterpret_cast<GetMethod>(table[113])(env, type, "answer", "()I") : nullptr;
    const int32_t result = method ? reinterpret_cast<CallInt>(table[131])(env, type, method, nullptr) : 0;
    if (reinterpret_cast<ExceptionCheck>(table[228])(env)) {
        reinterpret_cast<ExceptionAction>(table[16])(env);
        reinterpret_cast<ExceptionAction>(table[17])(env);
        return L" DEX probe raised a Java exception.";
    }
    if (!method) return L" DEX probe could not find DexProbe.answer.";
    if (result != 42) return L" DEX probe expected 42 and received " + std::to_wstring(result) + L".";
    return L" DexProbe.answer returned 42.";
}

std::wstring ProbeActivityClass(void* env, std::wstring_view class_name) {
    auto name = winand::encode_text(class_name, winand::Encoding::Utf8);
    for (auto& character : name)
        if (character == '.') character = '/';

    const auto* table = *static_cast<void***>(env);
    using FindClass = void* (BIONIC_CALL *)(void*, const char*);
    using IsAssignableFrom = unsigned char (BIONIC_CALL *)(void*, void*, void*);
    using ExceptionCheck = unsigned char (BIONIC_CALL *)(void*);
    using ExceptionAction = void (BIONIC_CALL *)(void*);
    const auto find = reinterpret_cast<FindClass>(table[6]);
    auto* type = find(env, name.c_str());
    auto* activity = type ? find(env, "android/app/Activity") : nullptr;
    if (reinterpret_cast<ExceptionCheck>(table[228])(env)) {
        reinterpret_cast<ExceptionAction>(table[16])(env);
        reinterpret_cast<ExceptionAction>(table[17])(env);
        return L" Could not load Activity class " + std::wstring(class_name) + L".";
    }
    if (!activity || !reinterpret_cast<IsAssignableFrom>(table[11])(env, type, activity))
        return L" Class " + std::wstring(class_name) + L" is not an Android Activity.";
    std::wstring result = L" Loaded Android Activity class " + std::wstring(class_name) + L".";
    using GetMethod = void* (BIONIC_CALL *)(void*, void*, const char*, const char*);
    using NewObject = void* (BIONIC_CALL *)(void*, void*, void*, const void*);
    auto* constructor = reinterpret_cast<GetMethod>(table[33])(env, type, "<init>", "()V");
    auto* instance = constructor ? reinterpret_cast<NewObject>(table[30])(env, type, constructor, nullptr) : nullptr;
    if (reinterpret_cast<ExceptionCheck>(table[228])(env)) {
        reinterpret_cast<ExceptionAction>(table[16])(env);
        reinterpret_cast<ExceptionAction>(table[17])(env);
        return result + L" Activity construction raised a Java exception.";
    }
    return result + (instance ? L" Activity instance constructed." : L" Activity construction failed.");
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
    const auto clear = reinterpret_cast<Clear>(table[17]);
    const auto delete_ref = reinterpret_cast<DeleteRef>(table[23]);
    auto* exception = reinterpret_cast<GetException>(table[15])(env);
    clear(env);
    if (!exception) return {};

    auto* type = reinterpret_cast<GetClass>(table[31])(env, exception);
    auto* to_string = type ? reinterpret_cast<GetMethod>(table[33])(
        env, type, "toString", "()Ljava/lang/String;") : nullptr;
    auto* text = to_string ? reinterpret_cast<CallObject>(table[36])(env, exception, to_string, nullptr) : nullptr;
    const auto* chars = text ? reinterpret_cast<GetChars>(table[169])(env, text, nullptr) : nullptr;
    const auto detail = chars ? winand::decode_text(chars) : std::wstring{};
    if (chars) reinterpret_cast<ReleaseChars>(table[170])(env, text, chars);
    clear(env);
    if (text) delete_ref(env, text);
    if (type) delete_ref(env, type);
    delete_ref(env, exception);
    return detail;
}

// ART can throw a preallocated NoClassDefFoundError without the missing class
// name. Resolve dependencies of ContextImpl.createSystemContext separately.
std::wstring DiagnoseSystemContextDependencies(void* env) {
    const auto* table = *static_cast<void***>(env);
    using FindClass = void* (BIONIC_CALL *)(void*, const char*);
    using DeleteRef = void (BIONIC_CALL *)(void*, void*);
    const auto find = reinterpret_cast<FindClass>(table[6]);
    const auto delete_ref = reinterpret_cast<DeleteRef>(table[23]);
    std::wstring result;
    for (const auto* name : {
        "android/content/ContextParams",
        "android/content/AttributionSource",
        "android/app/ContextImpl$ApplicationContentResolver",
        "android/app/ResourcesManager",
        "android/view/DisplayAdjustments",
        "android/hardware/display/DisplayManagerGlobal",
        "android/view/DisplayInfo",
        "android/util/DisplayMetrics",
    }) {
        if (auto* type = find(env, name)) {
            delete_ref(env, type);
            continue;
        }
        const auto detail = TakeJavaException(env);
        result += L" Could not resolve " + winand::decode_text(name);
        if (!detail.empty()) result += L": " + detail;
        result += L".";
    }
    return result;
}

std::wstring ProbeMainLooper(void* env) {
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
        return L" Android main Looper probe raised a Java exception.";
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
    // Split the stock ContextImpl.createSystemContext path to distinguish
    // package initialization from ContextImpl linkage and construction.
    auto* loaded_apk = find_class(env, "android/app/LoadedApk");
    auto* apk_constructor = loaded_apk ? get_instance_method(
        env, loaded_apk, "<init>", "(Landroid/app/ActivityThread;)V") : nullptr;
    const void* apk_argument = instance;
    auto* system_package = apk_constructor ? reinterpret_cast<NewObject>(table[30])(
        env, loaded_apk, apk_constructor, &apk_argument) : nullptr;
    if (has_exception(env)) {
        reinterpret_cast<ExceptionAction>(table[16])(env);
        reinterpret_cast<ExceptionAction>(table[17])(env);
        return result + L" Android system LoadedApk construction raised a Java exception.";
    }
    if (!system_package) return result + L" Android system LoadedApk unavailable.";
    result += L" Android system LoadedApk constructed.";
    auto* context_type = find_class(env, "android/app/ContextImpl");
    if (has_exception(env)) {
        reinterpret_cast<ExceptionAction>(table[16])(env);
        reinterpret_cast<ExceptionAction>(table[17])(env);
        return result + L" ContextImpl class resolution raised a Java exception.";
    }
    if (!context_type) return result + L" ContextImpl class unavailable.";
    auto* get_context = get_instance_method(env, activity_thread, "getSystemContext", "()Landroid/app/ContextImpl;");
    auto* context = get_context
        ? reinterpret_cast<CallObject>(table[36])(env, instance, get_context, nullptr) : nullptr;
    if (has_exception(env)) {
        const auto detail = TakeJavaException(env);
        result += detail.empty() ? L" System context creation raised a Java exception."
                                 : L" System context creation failed: " + detail + L".";
        return result + DiagnoseSystemContextDependencies(env);
    }
    return result + (context ? L" Android system ContextImpl created." : L" Android system context unavailable.");
}

std::wstring ProbeFrameworkResources(void* env) {
    const auto* table = *static_cast<void***>(env);
    using FindClass = void* (BIONIC_CALL *)(void*, const char*);
    using GetMethod = void* (BIONIC_CALL *)(void*, void*, const char*, const char*);
    using CallObject = void* (BIONIC_CALL *)(void*, void*, void*, const void*);
    using ExceptionCheck = unsigned char (BIONIC_CALL *)(void*);
    using ExceptionAction = void (BIONIC_CALL *)(void*);
    using GetStringLength = int (BIONIC_CALL *)(void*, void*);
    const auto has_exception = reinterpret_cast<ExceptionCheck>(table[228]);
    auto* resources = reinterpret_cast<FindClass>(table[6])(env, "android/content/res/Resources");
    auto* get_system = resources ? reinterpret_cast<GetMethod>(table[113])(
        env, resources, "getSystem", "()Landroid/content/res/Resources;") : nullptr;
    auto* system = get_system
        ? reinterpret_cast<CallObject>(table[116])(env, resources, get_system, nullptr) : nullptr;
    auto* get_string = system && !has_exception(env) ? reinterpret_cast<GetMethod>(table[33])(
        env, resources, "getString", "(I)Ljava/lang/String;") : nullptr;
    union Argument { int32_t integer; void* reference; };
    const Argument id{0x0104000a}; // android.R.string.ok
    auto* text = get_string ? reinterpret_cast<CallObject>(table[36])(env, system, get_string, &id) : nullptr;
    if (has_exception(env)) {
        reinterpret_cast<ExceptionAction>(table[16])(env);
        reinterpret_cast<ExceptionAction>(table[17])(env);
        return L" Framework resource lookup raised a Java exception.";
    }
    if (!text || reinterpret_cast<GetStringLength>(table[164])(env, text) <= 0)
        return L" Framework resource lookup returned no string.";
    return L" Framework resources resolved android.R.string.ok.";
}

struct ProbePackage {
    std::filesystem::path path;

    ~ProbePackage() {
        if (path.empty()) return;
        SetFileAttributesW(path.c_str(), FILE_ATTRIBUTE_NORMAL);
        DeleteFileW(path.c_str());
    }

    std::wstring Stage(const WinAndGuestV1& guest) {
        if (guest.package_count != 1 || !guest.packages || !guest.packages[0].data ||
            !guest.packages[0].size || guest.packages[0].size > INT64_MAX)
            throw std::runtime_error("ART package probe requires one nonempty APK payload");
        const auto& package = guest.packages[0];
        const auto directory = std::filesystem::temp_directory_path();
        wchar_t temporary[MAX_PATH]{};
        if (!GetTempFileNameW(directory.c_str(), L"WAP", 0, temporary))
            throw std::runtime_error("Cannot create ART probe APK");
        path = temporary;
        auto guest_path = path.generic_wstring();
        if (guest_path.size() < 3 || guest_path[1] != L':' || guest_path[2] != L'/' ||
            guest_path.find(L':', 2) != std::wstring::npos)
            throw std::runtime_error("ART probe APK requires a drive-letter temporary directory");
        std::ofstream stream(path, std::ios::binary | std::ios::trunc);
        stream.write(static_cast<const char*>(package.data), static_cast<std::streamsize>(package.size));
        stream.close();
        if (!stream || !SetFileAttributesW(path.c_str(), FILE_ATTRIBUTE_READONLY))
            throw std::runtime_error("Cannot stage ART probe APK as read-only");
        return L"/mnt/" + guest_path.substr(0, 1) + guest_path.substr(2);
    }
};

} // namespace

std::wstring ProbeJavaVm(const std::filesystem::path& system, void* entry, const WinAndGuestV1& guest,
                          void* register_framework, bool* vm_created) {
    if (vm_created) *vm_created = false;
    std::string boot = "-Xbootclasspath:";
    for (const wchar_t* jar : {L"apex/com.android.art/javalib/core-oj.jar",
                               L"apex/com.android.art/javalib/core-libart.jar",
                               L"apex/com.android.art/javalib/okhttp.jar",
                               L"apex/com.android.art/javalib/bouncycastle.jar",
                               L"apex/com.android.art/javalib/apache-xml.jar",
                               L"apex/com.android.i18n/javalib/core-icu4j.jar"}) {
        const std::filesystem::path relative(jar);
        if (!std::filesystem::is_regular_file(system / relative))
            return L"ART VM probe is missing " + relative.wstring();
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
                return L"ART framework probe is missing " + relative.wstring() + L".";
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
    wchar_t dex_path[32768]{};
    const auto dex_length = vm_created ? 0 : GetEnvironmentVariableW(L"WINAND_ART_DEX_PROBE", dex_path, std::size(dex_path));
    if (dex_length >= std::size(dex_path)) return L"ART DEX probe path is too long.";
    wchar_t activity_name[1024]{};
    const auto activity_length = vm_created ? 0 : GetEnvironmentVariableW(L"WINAND_ART_ACTIVITY_PROBE", activity_name,
                                                         std::size(activity_name));
    if (activity_length >= std::size(activity_name)) return L"ART Activity class name is too long.";
    if (activity_length && (!dex_length || !register_framework))
        return L"ART Activity class probe requires an APK classpath and framework JNI registration.";
    ProbePackage package;
    const std::wstring probe_path = std::wstring_view(dex_path) == L"package"
        ? package.Stage(guest) : std::wstring(dex_path);
    std::string class_path = "-Djava.class.path=";
    if (dex_length) class_path += winand::encode_text(probe_path, winand::Encoding::Utf8);
    std::vector<JavaVmOption> options{{boot.data(), nullptr}, {interpreted, nullptr},
                                      {no_image_compilation, nullptr}};
    if (dex_length) options.push_back({class_path.data(), nullptr});
    char jdwp_port[6]{};
    const DWORD port_size = ::GetEnvironmentVariableA("WINAND_ART_JDWP_PORT", jdwp_port, std::size(jdwp_port));
    unsigned port = 0;
    if (port_size) {
        if (port_size >= std::size(jdwp_port)) return L"Invalid ART JDWP port.";
        const auto parsed = std::from_chars(jdwp_port, jdwp_port + port_size, port);
        if (parsed.ec != std::errc{} || parsed.ptr != jdwp_port + port_size || port == 0 || port > 65535)
            return L"Invalid ART JDWP port.";
    }
    std::string jvmti = "-Xplugin:libopenjdkjvmti.so";
    std::string agent;
    if (port) {
        agent = "-agentpath:libjdwp.so=transport=dt_socket,server=y,suspend=n,address=127.0.0.1:" +
            std::to_string(port);
        options.push_back({jvmti.data(), nullptr});
        options.push_back({agent.data(), nullptr});
    }
    JavaVmArguments args{0x00010006, static_cast<int>(options.size()), options.data(), 0};
    using Create = int (BIONIC_CALL *)(void**, void**, JavaVmArguments*);
    const winand::GuestFsScope tls;
    if (!tls.active()) return L"ART VM probe could not install guest FS TLS.";
    if (!vm_created) std::fputs("ART probe: calling JNI_CreateJavaVM\n", stderr);
    void* vm = nullptr;
    void* env = nullptr;
    const int result = reinterpret_cast<Create>(entry)(&vm, &env, &args);
    if (result != 0 || !vm || !env)
        return L"ART JNI_CreateJavaVM returned " + std::to_wstring(result) + L".";
    if (vm_created) *vm_created = true;
    std::wstring registration_result;
    if (register_framework) {
        using Register = int (BIONIC_CALL *)(void*);
        std::fputs("ART probe: calling registerFrameworkNatives\n", stderr);
        const int registered = reinterpret_cast<Register>(register_framework)(env);
        registration_result = L" registerFrameworkNatives returned " + std::to_wstring(registered) + L".";
        if (registered == 0) {
            registration_result += ProbeMainLooper(env);
            registration_result += ProbeFrameworkResources(env);
        }
    }
    const auto dex_result = activity_length ? ProbeActivityClass(env, activity_name)
        : dex_length ? ProbeDexMethod(env) : std::wstring{};
    // The first three invocation slots are reserved by JNI.
    using Destroy = int (BIONIC_CALL *)(void*);
    const auto* functions = *static_cast<void***>(vm);
    const int destroyed = reinterpret_cast<Destroy>(functions[3])(vm);
    return L"ART JNI_CreateJavaVM succeeded. DestroyJavaVM returned " +
        std::to_wstring(destroyed) + L"." + registration_result + dex_result + L" Android Activity startup is unavailable.";
}

} // namespace winand::runtime
