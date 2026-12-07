#include <windows.h>
#include "art_vm_startup.h"

#include "encoding.h"
#include "libc/tls.h"

#include <cstdio>
#include <charconv>
#include <fstream>
#include <algorithm>
#include <climits>
#include <cstdint>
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

struct JValue {
    union {
        unsigned char z;
        int i;
        void* l;
    } value{};
};

std::wstring GuestPath(const std::filesystem::path& path) {
    auto host = std::filesystem::absolute(path).generic_wstring();
    if (host.size() < 3 || host[1] != L':' || host[2] != L'/')
        throw std::runtime_error("APK staging path is not on a mounted Windows drive");
    std::wstring guest = L"/mnt/";
    guest += host[0];
    guest.append(host.begin() + 2, host.end());
    std::replace(guest.begin(), guest.end(), L'\\', L'/');
    return guest;
}

std::wstring LoadLauncherClass(JavaVmSession& session, const AppStartup& app, bool& loaded) {
    loaded = false;
    if (app.apk_files.empty() || app.package_id.empty() || app.launcher_activity.empty())
        return L" APK launcher metadata or APK files are unavailable.";
    if (app.apk_files.size() > 64)
        return L" Too many APK splits were supplied for class loading.";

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
    using NewString = void* (BIONIC_CALL *)(void*, const std::uint16_t*, int);
    using DeleteLocal = void (BIONIC_CALL *)(void*, void*);
    using ExceptionCheck = unsigned char (BIONIC_CALL *)(void*);
    using ExceptionClear = void (BIONIC_CALL *)(void*);
    const auto find_class = reinterpret_cast<FindClass>(table[6]);
    const auto get_method = reinterpret_cast<GetMethod>(table[33]);
    const auto get_static_method = reinterpret_cast<GetStaticMethod>(table[113]);
    const auto new_object = reinterpret_cast<NewObjectA>(table[30]);
    const auto call_object = reinterpret_cast<CallObjectA>(table[36]);
    const auto call_static_object = reinterpret_cast<CallStaticObjectA>(table[116]);
    const auto new_string = reinterpret_cast<NewString>(table[163]);
    const auto delete_local = reinterpret_cast<DeleteLocal>(table[23]);
    const auto exception_check = reinterpret_cast<ExceptionCheck>(table[228]);
    const auto exception_clear = reinterpret_cast<ExceptionClear>(table[17]);
    struct LocalReferences {
        void* env;
        DeleteLocal destroy;
        std::vector<void*> references;
        ~LocalReferences() {
            for (auto* reference : references) if (reference) destroy(env, reference);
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

    auto* load_class = get_method(env, class_loader_class, "loadClass", "(Ljava/lang/String;)Ljava/lang/Class;");
    if (!load_class || exception_check(env)) {
        const auto detail = failed(L"Finding ClassLoader.loadClass");
        return detail.empty() ? L" ClassLoader.loadClass is unavailable." : detail;
    }
    auto* class_name = make_string(app.launcher_activity);
    if (!class_name) return L" Cannot create the launcher Activity class name.";
    JValue class_arguments[1]{};
    class_arguments[0].value.l = class_name;
    auto* activity_class = refs.Keep(call_object(env, app_loader, load_class, class_arguments));
    if (auto error = failed(L"Loading the launcher Activity class"); !error.empty()) return error;
    if (!activity_class) return L" The launcher Activity class was not found in the APK files.";

    auto* instrumentation_class = refs.Keep(find_class(env, "android/app/Instrumentation"));
    auto* instrumentation_constructor = instrumentation_class
        ? get_method(env, instrumentation_class, "<init>", "()V") : nullptr;
    auto* instrumentation = instrumentation_constructor
        ? refs.Keep(new_object(env, instrumentation_class, instrumentation_constructor, nullptr)) : nullptr;
    if (auto error = failed(L"Creating Instrumentation"); !error.empty()) return error;
    if (!instrumentation) return L" Instrumentation construction failed.";

    auto* app_info_class = refs.Keep(find_class(env, "android/content/pm/ApplicationInfo"));
    auto* app_info_constructor = app_info_class ? get_method(env, app_info_class, "<init>", "()V") : nullptr;
    auto* app_info = app_info_constructor
        ? refs.Keep(new_object(env, app_info_class, app_info_constructor, nullptr)) : nullptr;
    if (auto error = failed(L"Creating ApplicationInfo"); !error.empty()) return error;
    if (!app_info) return L" ApplicationInfo construction failed.";

    const auto set_object_field = reinterpret_cast<void (BIONIC_CALL *)(void*, void*, void*, void*)>(table[104]);
    const auto get_field = reinterpret_cast<void* (BIONIC_CALL *)(void*, void*, const char*, const char*)>(table[94]);
    const auto set_int_field = reinterpret_cast<void (BIONIC_CALL *)(void*, void*, void*, int)>(table[109]);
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
    const auto data_path = GuestPath(app.native_library_directory / L"data");
    if (!set_string_field(app_info, app_info_class, "packageName", app.package_id) ||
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
        auto* splits = refs.Keep(reinterpret_cast<NewObjectArray>(table[172])(env, count, string_class, nullptr));
        for (int index = 0; splits && index < count; ++index) {
            const auto path = GuestPath(app.apk_files[static_cast<size_t>(index) + 1]);
            auto* split_path = make_string(path);
            if (!split_path) break;
            reinterpret_cast<SetObjectArray>(table[174])(env, splits, index, split_path);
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
        ? reinterpret_cast<GetStaticField>(table[144])(env, compatibility_class,
            "DEFAULT_COMPATIBILITY_INFO", "Landroid/content/res/CompatibilityInfo;") : nullptr;
    auto* compatibility_field = compatibility_field_id
        ? reinterpret_cast<GetStaticObject>(table[145])(env, compatibility_class, compatibility_field_id) : nullptr;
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
    application_arguments[0].value.l = app_loader;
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
        reinterpret_cast<void (BIONIC_CALL *)(void*, void*, void*, const void*)>(table[63])(
            env, session.activity_thread(), add_application, single_argument);
    }
    if (auto error = failed(L"Registering the Android Application"); !error.empty()) return error;
    auto* application_on_create = get_method(env, instrumentation_class, "callApplicationOnCreate",
        "(Landroid/app/Application;)V");
    if (!application_on_create) return L" Instrumentation.callApplicationOnCreate is unavailable.";
    single_argument[0].value.l = application;
    reinterpret_cast<void (BIONIC_CALL *)(void*, void*, void*, const void*)>(table[63])(
        env, instrumentation, application_on_create, single_argument);
    if (auto error = failed(L"Running Application.onCreate"); !error.empty()) return error;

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
    new_activity_arguments[0].value.l = app_loader;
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
        "(Landroid/content/Context;Landroid/app/ActivityThread;Landroid/app/Instrumentation;Landroid/os/IBinder;ILandroid/app/Application;Landroid/content/Intent;Landroid/content/pm/ActivityInfo;Ljava/lang/CharSequence;Landroid/app/Activity;Ljava/lang/String;Landroid/app/Activity$NonConfigurationInstances;Landroid/content/res/Configuration;Ljava/lang/String;Lcom/android/internal/app/IVoiceInteractor;Landroid/view/Window;Landroid/app/Activity$ActivityConfigCallback;Landroid/os/IBinder;Landroid/os/IBinder;)V";
    auto* attach_activity = activity_class ? get_method(env, activity_class, "attach", attach_signature) : nullptr;
    if (!attach_activity) return L" Activity.attach is unavailable.";
    JValue attach_arguments[19]{};
    attach_arguments[0].value.l = app_context;
    attach_arguments[1].value.l = session.activity_thread();
    attach_arguments[2].value.l = instrumentation;
    attach_arguments[4].value.i = 0;
    attach_arguments[5].value.l = application;
    attach_arguments[6].value.l = intent;
    attach_arguments[7].value.l = activity_info;
    attach_arguments[8].value.l = activity_info_title;
    attach_arguments[12].value.l = configuration;
    reinterpret_cast<void (BIONIC_CALL *)(void*, void*, void*, const void*)>(table[63])(
        env, activity, attach_activity, attach_arguments);
    if (auto error = failed(L"Attaching the launcher Activity"); !error.empty()) return error;
    auto* set_theme = get_method(env, activity_class, "setTheme", "(I)V");
    if (set_theme) {
        JValue theme_argument[1]{};
        theme_argument[0].value.i = static_cast<int>(app.activity_theme ? app.activity_theme : app.application_theme);
        reinterpret_cast<void (BIONIC_CALL *)(void*, void*, void*, const void*)>(table[63])(
            env, activity, set_theme, theme_argument);
    }
    auto* call_create = get_method(env, instrumentation_class, "callActivityOnCreate",
        "(Landroid/app/Activity;Landroid/os/Bundle;)V");
    auto* call_start = get_method(env, instrumentation_class, "callActivityOnStart", "(Landroid/app/Activity;)V");
    auto* call_resume = get_method(env, instrumentation_class, "callActivityOnResume", "(Landroid/app/Activity;)V");
    if (!call_create || !call_start || !call_resume) return L" Instrumentation lifecycle methods are unavailable.";
    JValue lifecycle_arguments[2]{};
    lifecycle_arguments[0].value.l = activity;
    reinterpret_cast<void (BIONIC_CALL *)(void*, void*, void*, const void*)>(table[63])(
        env, instrumentation, call_create, lifecycle_arguments);
    if (auto error = failed(L"Running Activity.onCreate"); !error.empty()) return error;
    single_argument[0].value.l = activity;
    reinterpret_cast<void (BIONIC_CALL *)(void*, void*, void*, const void*)>(table[63])(
        env, instrumentation, call_start, single_argument);
    if (auto error = failed(L"Running Activity.onStart"); !error.empty()) return error;
    reinterpret_cast<void (BIONIC_CALL *)(void*, void*, void*, const void*)>(table[63])(
        env, instrumentation, call_resume, single_argument);
    if (auto error = failed(L"Running Activity.onResume"); !error.empty()) return error;

    auto* retained_loader = session.NewGlobalReference(app_loader);
    auto* retained_activity = session.NewGlobalReference(activity);
    if (!retained_loader || !retained_activity) {
        session.DeleteGlobalReference(retained_loader);
        session.DeleteGlobalReference(retained_activity);
        if (exception_check(env)) exception_clear(env);
        return L" The launcher Activity could not be retained in the ART session.";
    }
    session.SetAppObjects(retained_loader, retained_activity);
    loaded = true;
    return L" APK Application and launcher Activity were created, attached, and resumed: " +
        app.launcher_activity + L".";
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

void JavaVmSession::SetAppObjects(void* class_loader, void* launcher_activity) noexcept {
    app_class_loader_ = class_loader;
    launcher_activity_ = launcher_activity;
}

int JavaVmSession::Destroy() noexcept {
    if (!vm_) return 0;
    if (!destroy_) return ERROR_INVALID_FUNCTION;
    const winand::GuestFsScope fs;
    const winand::GuestGsTranslationScope gs;
    if (!fs.active()) return ERROR_NOT_SUPPORTED;
    DeleteGlobalReference(activity_thread_);
    DeleteGlobalReference(system_context_);
    DeleteGlobalReference(app_class_loader_);
    DeleteGlobalReference(launcher_activity_);
    activity_thread_ = nullptr;
    system_context_ = nullptr;
    app_class_loader_ = nullptr;
    launcher_activity_ = nullptr;
    const int result = destroy_(vm_);
    if (result == 0) {
        vm_ = nullptr;
        env_ = nullptr;
        destroy_ = nullptr;
    }
    return result;
}

std::wstring StartJavaVm(const std::filesystem::path& system, void* entry,
                         void* register_framework, const AppStartup* app,
                         std::unique_ptr<JavaVmSession>& session,
                         bool& system_context_created, bool& activity_resumed) {
    session.reset();
    system_context_created = false;
    activity_resumed = false;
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
            if (system_context_created && app) {
                const auto app_start = ::GetTickCount64();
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
