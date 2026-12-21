#include <windows.h>

#include "art_software_renderer.h"
#include "art_vm_startup.h"
#include "winand/jni_guest_dispatch.h"
#include "encoding.h"
#include "libc/tls.h"

#include <bit>
#include <cstdio>
#include <limits>
#include <string>
#include <string_view>

namespace winand::runtime {
namespace {

struct JValue {
    union {
        void* l = nullptr;
        unsigned char z;
        int i;
        long long j;
    } value;
};

static_assert(sizeof(JValue) == sizeof(void*));
static_assert(JValue{}.value.l == nullptr);

class LocalFrame final {
public:
    explicit LocalFrame(void* env) : env_(env) {
        const auto* table = *static_cast<void***>(env_);
        using Push = int (BIONIC_CALL *)(void*, int);
        active_ = winand::guest::MakeGuestJniFunction<Push>(table, 19)(env_, 48) == 0;
    }

    ~LocalFrame() {
        if (!active_) return;
        try {
                const auto* table = *static_cast<void***>(env_);
                using Pop = void* (BIONIC_CALL *)(void*, void*);
                winand::guest::MakeGuestJniFunction<Pop>(table, 20)(env_, nullptr);
        } catch (...) {
        }
    }

    explicit operator bool() const noexcept { return active_; }

private:
    void* env_;
    bool active_ = false;
};

struct NativeMethod {
    const char* name;
    const char* signature;
    void* function;
};

void BIONIC_CALL SkipHardwareBufferAllocatorPreinit(void*, void*) noexcept {}

bool HasException(void* env) {
    const auto* table = *static_cast<void***>(env);
    using Check = unsigned char (BIONIC_CALL *)(void*);
    return winand::guest::MakeGuestJniFunction<Check>(table, 228)(env) != 0;
}

void ClearException(void* env) {
    const auto* table = *static_cast<void***>(env);
    using Clear = void (BIONIC_CALL *)(void*);
    winand::guest::MakeGuestJniFunction<Clear>(table, 17)(env);
}

std::wstring FormatJavaExceptionStack(void* env, void* throwable) {
    const auto* table = *static_cast<void***>(env);
    using FindClass = void* (BIONIC_CALL *)(void*, const char*);
    using GetStaticMethod = void* (BIONIC_CALL *)(void*, void*, const char*, const char*);
    using CallStaticObject = void* (BIONIC_CALL *)(void*, void*, void*, const void*);
    using GetChars = const char* (BIONIC_CALL *)(void*, void*, unsigned char*);
    using ReleaseChars = void (BIONIC_CALL *)(void*, void*, const char*);
    using DeleteReference = void (BIONIC_CALL *)(void*, void*);

    const auto find_class = winand::guest::MakeGuestJniFunction<FindClass>(table, 6);
    const auto get_static_method = winand::guest::MakeGuestJniFunction<GetStaticMethod>(table, 113);
    const auto call_static_object = winand::guest::MakeGuestJniFunction<CallStaticObject>(table, 116);
    const auto delete_reference = winand::guest::MakeGuestJniFunction<DeleteReference>(table, 23);

    auto* log_class = find_class(env, "android/util/Log");
    auto* get_stack_trace = log_class
        ? get_static_method(env, log_class, "getStackTraceString",
            "(Ljava/lang/Throwable;)Ljava/lang/String;") : nullptr;
    if (HasException(env) || !get_stack_trace) {
        if (HasException(env)) ClearException(env);
        if (log_class) delete_reference(env, log_class);
        return {};
    }

    JValue stack_arguments[1]{};
    stack_arguments[0].value.l = throwable;
    auto* text = call_static_object(env, log_class, get_stack_trace, stack_arguments);
    std::wstring result;
    if (text && !HasException(env)) {
        const auto* chars = winand::guest::MakeGuestJniFunction<GetChars>(table, 169)(env, text, nullptr);
        if (chars) {
            result = winand::decode_text(chars);
            winand::guest::MakeGuestJniFunction<ReleaseChars>(table, 170)(env, text, chars);
        }
    }
    if (HasException(env)) ClearException(env);

    if (text) delete_reference(env, text);
    delete_reference(env, log_class);
    return result;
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
    using DeleteReference = void (BIONIC_CALL *)(void*, void*);
    using NewLocalReference = void* (BIONIC_CALL *)(void*, void*);
    using Throw = int (BIONIC_CALL *)(void*, void*);
    using DescribeException = void (BIONIC_CALL *)(void*);

    const auto clear = winand::guest::MakeGuestJniFunction<Clear>(table, 17);
    const auto delete_reference = winand::guest::MakeGuestJniFunction<DeleteReference>(table, 23);
    auto* exception = winand::guest::MakeGuestJniFunction<GetException>(table, 15)(env);
    clear(env);
    if (!exception) return {};
    auto* diagnostic_exception = winand::guest::MakeGuestJniFunction<NewLocalReference>(table, 25)(
        env, exception);
    clear(env);

    const auto get_class = winand::guest::MakeGuestJniFunction<GetClass>(table, 31);
    const auto get_method = winand::guest::MakeGuestJniFunction<GetMethod>(table, 33);
    const auto call_object = winand::guest::MakeGuestJniFunction<CallObject>(table, 36);
    std::wstring detail;
    for (unsigned depth = 0; exception && depth < 8; ++depth) {
        auto* type = get_class(env, exception);
        auto* to_string = type
            ? get_method(env, type, "toString", "()Ljava/lang/String;") : nullptr;
        auto* text = to_string ? call_object(env, exception, to_string, nullptr) : nullptr;
        const auto* chars = text
            ? winand::guest::MakeGuestJniFunction<GetChars>(table, 169)(env, text, nullptr) : nullptr;
        if (chars) {
            if (!detail.empty()) detail += L"; caused by ";
            detail += winand::decode_text(chars);
            winand::guest::MakeGuestJniFunction<ReleaseChars>(table, 170)(env, text, chars);
        }
        clear(env);
        if (text) delete_reference(env, text);

        auto* get_cause = type
            ? get_method(env, type, "getCause", "()Ljava/lang/Throwable;") : nullptr;
        auto* cause = get_cause ? call_object(env, exception, get_cause, nullptr) : nullptr;
        clear(env);
        if (type) delete_reference(env, type);
        delete_reference(env, exception);
        exception = cause;
    }
    if (exception) delete_reference(env, exception);
    if (diagnostic_exception) {
        const auto stack = FormatJavaExceptionStack(env, diagnostic_exception);
        if (!stack.empty()) {
            if (!detail.empty()) detail.append(L"\n");
            detail.append(stack);
        }
    }
    if (detail.empty() && diagnostic_exception) {
        // Preserve ART's own report if the Java-level formatting path also fails.
        if (winand::guest::MakeGuestJniFunction<Throw>(table, 13)(env, diagnostic_exception) == 0) {
            winand::guest::MakeGuestJniFunction<DescribeException>(table, 16)(env);
            clear(env);
        }
    }
    if (diagnostic_exception) delete_reference(env, diagnostic_exception);
    return detail;
}

bool FailOnJavaException(void* env, std::wstring_view operation,
                         std::wstring& error) {
    if (!HasException(env)) return false;
    error.assign(L"Android ");
    error.append(operation);
    error.append(L" raised a Java exception during rendering.");
    const auto detail = TakeJavaException(env);
    if (!detail.empty()) {
        error.append(L" ");
        error.append(detail);
    }
    return true;
}

void* FindClass(void* env, const char* name) {
    const auto* table = *static_cast<void***>(env);
    using Find = void* (BIONIC_CALL *)(void*, const char*);
    return winand::guest::MakeGuestJniFunction<Find>(table, 6)(env, name);
}

void* GetMethod(void* env, void* type, const char* name, const char* signature) {
    const auto* table = *static_cast<void***>(env);
    using Get = void* (BIONIC_CALL *)(void*, void*, const char*, const char*);
    return winand::guest::MakeGuestJniFunction<Get>(table, 33)(env, type, name, signature);
}

void* CallObject(void* env, void* instance, void* method, const JValue* arguments) {
    const auto* table = *static_cast<void***>(env);
    using Call = void* (BIONIC_CALL *)(void*, void*, void*, const JValue*);
    return winand::guest::MakeGuestJniFunction<Call>(table, 36)(env, instance, method, arguments);
}

void CallVoid(void* env, void* instance, void* method, const JValue* arguments) {
    const auto* table = *static_cast<void***>(env);
    using Call = void (BIONIC_CALL *)(void*, void*, void*, const JValue*);
    winand::guest::MakeGuestJniFunction<Call>(table, 63)(env, instance, method, arguments);
}

bool CallBoolean(void* env, void* instance, void* method, const JValue* arguments) {
    const auto* table = *static_cast<void***>(env);
    using Call = unsigned char (BIONIC_CALL *)(void*, void*, void*, const JValue*);
    return winand::guest::MakeGuestJniFunction<Call>(table, 39)(env, instance, method, arguments) != 0;
}

} // namespace

void ArtSoftwareRenderer::ReleaseSurface(JavaVmSession& vm) noexcept {
    try {
        if (!surface_ && !surface_texture_) return;
        auto* env = vm.env();
        LocalFrame locals(env);
        const auto release = [&](void* instance, const char* type, const char* name) {
            if (!instance || !locals) return;
            auto* cls = FindClass(env, type);
            auto* method = cls ? GetMethod(env, cls, name, "()V") : nullptr;
            if (method) CallVoid(env, instance, method, nullptr);
            if (HasException(env)) ClearException(env);
        };
        release(surface_, "android/view/Surface", "hwuiDestroy");
        release(surface_, "android/view/Surface", "release");
        release(surface_texture_, "android/graphics/SurfaceTexture", "release");
        vm.DeleteGlobalReference(surface_);
        vm.DeleteGlobalReference(surface_texture_);
        surface_ = surface_texture_ = nullptr;
        surface_width_ = surface_height_ = 0;
    } catch (...) {
        surface_ = surface_texture_ = nullptr;
        surface_width_ = surface_height_ = 0;
    }
}

void ArtSoftwareRenderer::Reset(JavaVmSession& vm) noexcept {
    try {
        ReleaseSurface(vm);
        if (attached_ && decor_view_ && vm.env()) {
            const auto* table = *static_cast<void***>(vm.env());
            using Find = void* (BIONIC_CALL *)(void*, const char*);
            using GetMethod = void* (BIONIC_CALL *)(void*, void*, const char*, const char*);
            using CallVoidMethod = void (BIONIC_CALL *)(void*, void*, void*, const void*);
            using ExceptionCheck = unsigned char (BIONIC_CALL *)(void*);
            using ExceptionClear = void (BIONIC_CALL *)(void*);
            auto* type = winand::guest::MakeGuestJniFunction<Find>(table, 6)(vm.env(), "android/view/View");
            auto* detach = type ? winand::guest::MakeGuestJniFunction<GetMethod>(table, 33)(
                vm.env(), type, "dispatchDetachedFromWindow", "()V") : nullptr;
            if (detach) winand::guest::MakeGuestJniFunction<CallVoidMethod>(table, 63)(
                vm.env(), decor_view_, detach, nullptr);
            if (winand::guest::MakeGuestJniFunction<ExceptionCheck>(table, 228)(vm.env()))
                winand::guest::MakeGuestJniFunction<ExceptionClear>(table, 17)(vm.env());
        }
        vm.DeleteGlobalReference(view_root_);
        vm.DeleteGlobalReference(decor_view_);
        vm.DeleteGlobalReference(bitmap_);
        vm.DeleteGlobalReference(canvas_);
        vm.DeleteGlobalReference(pixels_array_);
        vm.DeleteGlobalReference(pixel_buffer_);
        view_root_ = nullptr;
        decor_view_ = nullptr;
        bitmap_ = nullptr;
        canvas_ = nullptr;
        pixels_array_ = nullptr;
        pixel_buffer_ = nullptr;
        direct_pixels_ = nullptr;
        direct_validation_frames_ = -1;
        pixels_.clear();
        width_ = 0;
        height_ = 0;
        activity_generation_ = 0;
        attached_ = false;
    } catch (...) {
        view_root_ = nullptr;
        decor_view_ = nullptr;
        bitmap_ = nullptr;
        canvas_ = nullptr;
        pixels_array_ = nullptr;
        pixel_buffer_ = nullptr;
        direct_pixels_ = nullptr;
        direct_validation_frames_ = -1;
        pixels_.clear();
        width_ = 0;
        height_ = 0;
        activity_generation_ = 0;
        attached_ = false;
    }
}

bool ArtSoftwareRenderer::AttachDecorView(JavaVmSession& vm, void* decor_view,
                                         std::wstring& error) {
    auto* env = vm.env();
    LocalFrame locals(env);
    if (!locals) {
        error = L"ART could not allocate JNI local references for the Android window root.";
        return false;
    }

    const auto* table = *static_cast<void***>(env);
    using RegisterNatives = int (BIONIC_CALL *)(void*, void*, const NativeMethod*, int);
    using GetObjectField = void* (BIONIC_CALL *)(void*, void*, void*);
    using GetField = void* (BIONIC_CALL *)(void*, void*, const char*, const char*);
    using NewObject = void* (BIONIC_CALL *)(void*, void*, void*, const void*);
    using CallVoidMethod = void (BIONIC_CALL *)(void*, void*, void*, const void*);
    using ExceptionCheck = unsigned char (BIONIC_CALL *)(void*);

    const auto fail = [&](std::wstring_view operation) {
        error.assign(L"Android ");
        error.append(operation);
        error.append(L" failed while attaching the Activity DecorView.");
        if (winand::guest::MakeGuestJniFunction<ExceptionCheck>(table, 228)(env)) {
            const auto detail = TakeJavaException(env);
            if (!detail.empty()) {
                error.append(L" Java exception:\n");
                error.append(detail);
            }
        }
        return false;
    };

    if (!allocator_preinit_disabled_) {
        // ViewRootImpl warms the process-wide Gralloc allocator before first
        // traversal. This host is using a software Canvas fallback and has no
        // Android Gralloc mapper, so replace only that unused warm-up entry
        // point before constructing ViewRootImpl.
        auto* renderer_class = FindClass(env, "android/graphics/HardwareRenderer");
        if (!renderer_class || HasException(env))
            return fail(L"HardwareRenderer class lookup");
        const NativeMethod method{
            "preInitBufferAllocator", "()V",
            reinterpret_cast<void*>(&SkipHardwareBufferAllocatorPreinit)};
        const int registered = winand::guest::MakeGuestJniFunction<RegisterNatives>(table, 215)(
            env, renderer_class, &method, 1);
        if (registered != 0 || HasException(env))
            return fail(L"software Gralloc warm-up override");
        allocator_preinit_disabled_ = true;
    }

    auto* activity_class = FindClass(env, "android/app/Activity");
    auto* get_window_manager = activity_class
        ? GetMethod(env, activity_class, "getWindowManager", "()Landroid/view/WindowManager;")
        : nullptr;
    auto* window_manager = get_window_manager
        ? CallObject(env, vm.launcher_activity(), get_window_manager, nullptr) : nullptr;
    auto* window_manager_class = window_manager
        ? FindClass(env, "android/view/WindowManager") : nullptr;
    auto* get_display = window_manager_class
        ? GetMethod(env, window_manager_class, "getDefaultDisplay", "()Landroid/view/Display;")
        : nullptr;
    auto* display = get_display
        ? CallObject(env, window_manager, get_display, nullptr) : nullptr;
    auto* root_class = display ? FindClass(env, "android/view/ViewRootImpl") : nullptr;
    auto* constructor = root_class
        ? GetMethod(env, root_class, "<init>",
            "(Landroid/content/Context;Landroid/view/Display;)V") : nullptr;
    if (HasException(env) || !activity_class || !get_window_manager || !window_manager ||
        !window_manager_class || !get_display || !display || !root_class || !constructor)
        return fail(L"ViewRootImpl setup");

    JValue root_arguments[2]{};
    root_arguments[0].value.l = vm.launcher_activity();
    root_arguments[1].value.l = display;
    auto* root = winand::guest::MakeGuestJniFunction<NewObject>(table, 30)(
        env, root_class, constructor, root_arguments);
    if (HasException(env) || !root) return fail(L"ViewRootImpl construction");

    auto* attach_info_field = winand::guest::MakeGuestJniFunction<GetField>(table, 94)(
        env, root_class, "mAttachInfo", "Landroid/view/View$AttachInfo;");
    auto* attach_info = attach_info_field
        ? winand::guest::MakeGuestJniFunction<GetObjectField>(table, 95)(env, root, attach_info_field) : nullptr;
    auto* view_class = FindClass(env, "android/view/View");
    auto* attach = view_class
        ? GetMethod(env, view_class, "dispatchAttachedToWindow",
            "(Landroid/view/View$AttachInfo;I)V") : nullptr;
    if (HasException(env) || !attach_info || !attach)
        return fail(L"ViewRootImpl AttachInfo lookup");

    JValue attach_arguments[2]{};
    attach_arguments[0].value.l = attach_info;
    attach_arguments[1].value.i = 0; // View.VISIBLE.
    winand::guest::MakeGuestJniFunction<CallVoidMethod>(table, 63)(
        env, decor_view, attach, attach_arguments);
    if (HasException(env)) return fail(L"DecorView attachment");

    view_root_ = vm.NewGlobalReference(root);
    if (!view_root_) {
        error = L"ART could not retain the software ViewRootImpl.";
        return false;
    }
    attached_ = true;
    return true;
}

bool ArtSoftwareRenderer::CacheDecorView(JavaVmSession& vm, std::wstring& error) {
    if (decor_view_) return true;
    auto* env = vm.env();
    LocalFrame locals(env);
    if (!locals) {
        error = L"ART could not allocate JNI local references for Android view rendering.";
        return false;
    }
    auto* activity_class = FindClass(env, "android/app/Activity");
    auto* get_window = activity_class
        ? GetMethod(env, activity_class, "getWindow", "()Landroid/view/Window;") : nullptr;
    auto* window = get_window ? CallObject(env, vm.launcher_activity(), get_window, nullptr) : nullptr;
    auto* window_class = window ? FindClass(env, "android/view/Window") : nullptr;
    auto* get_decor = window_class
        ? GetMethod(env, window_class, "getDecorView", "()Landroid/view/View;") : nullptr;
    auto* decor = get_decor ? CallObject(env, window, get_decor, nullptr) : nullptr;
    if (HasException(env) || !decor) {
        if (HasException(env)) ClearException(env);
        error = L"Android did not provide the launcher Activity's DecorView.";
        return false;
    }
    decor_view_ = vm.NewGlobalReference(decor);
    if (!decor_view_) {
        error = L"ART could not retain the Android DecorView for frame rendering.";
        return false;
    }
    if (!AttachDecorView(vm, decor, error)) return false;
    return true;
}

bool ArtSoftwareRenderer::Resize(JavaVmSession& vm, std::uint32_t width,
                                 std::uint32_t height, std::wstring& error) {
    if (bitmap_ && canvas_ && pixels_array_ && width_ == width && height_ == height)
        return true;
    auto* env = vm.env();
    LocalFrame locals(env);
    if (!locals) {
        error = L"ART could not allocate JNI local references for the Android frame buffer.";
        return false;
    }

    const auto* table = *static_cast<void***>(env);
    using GetStaticField = void* (BIONIC_CALL *)(void*, void*, const char*, const char*);
    using GetStaticObject = void* (BIONIC_CALL *)(void*, void*, void*);
    using GetStaticMethod = void* (BIONIC_CALL *)(void*, void*, const char*, const char*);
    using CallStaticObject = void* (BIONIC_CALL *)(void*, void*, void*, const JValue*);
    using NewObject = void* (BIONIC_CALL *)(void*, void*, void*, const JValue*);
    using NewIntArray = void* (BIONIC_CALL *)(void*, int);

    auto* config_class = FindClass(env, "android/graphics/Bitmap$Config");
    auto* config_field = config_class
        ? winand::guest::MakeGuestJniFunction<GetStaticField>(table, 144)(env, config_class, "ARGB_8888",
            "Landroid/graphics/Bitmap$Config;") : nullptr;
    auto* config = config_field
        ? winand::guest::MakeGuestJniFunction<GetStaticObject>(table, 145)(env, config_class, config_field) : nullptr;
    auto* bitmap_class = FindClass(env, "android/graphics/Bitmap");
    auto* create_bitmap = bitmap_class
        ? winand::guest::MakeGuestJniFunction<GetStaticMethod>(table, 113)(env, bitmap_class, "createBitmap",
            "(IILandroid/graphics/Bitmap$Config;)Landroid/graphics/Bitmap;") : nullptr;
    JValue bitmap_arguments[3]{};
    bitmap_arguments[0].value.i = static_cast<int>(width);
    bitmap_arguments[1].value.i = static_cast<int>(height);
    bitmap_arguments[2].value.l = config;
    auto* bitmap = create_bitmap
        ? winand::guest::MakeGuestJniFunction<CallStaticObject>(table, 116)(env, bitmap_class, create_bitmap,
            bitmap_arguments) : nullptr;
    auto* canvas_class = FindClass(env, "android/graphics/Canvas");
    auto* canvas_constructor = canvas_class
        ? GetMethod(env, canvas_class, "<init>", "(Landroid/graphics/Bitmap;)V") : nullptr;
    JValue canvas_arguments[1]{};
    canvas_arguments[0].value.l = bitmap;
    auto* canvas = canvas_constructor
        ? winand::guest::MakeGuestJniFunction<NewObject>(table, 30)(env, canvas_class, canvas_constructor,
            canvas_arguments) : nullptr;
    const auto pixel_count = static_cast<int>(static_cast<std::uint64_t>(width) * height);
    auto* pixels_array = winand::guest::MakeGuestJniFunction<NewIntArray>(table, 179)(env, pixel_count);
    if (HasException(env) || !config || !bitmap || !canvas || !pixels_array) {
        if (HasException(env)) ClearException(env);
        error = L"Android could not allocate an ARGB_8888 software frame buffer.";
        return false;
    }

    auto* retained_bitmap = vm.NewGlobalReference(bitmap);
    auto* retained_canvas = vm.NewGlobalReference(canvas);
    auto* retained_array = vm.NewGlobalReference(pixels_array);
    if (!retained_bitmap || !retained_canvas || !retained_array) {
        vm.DeleteGlobalReference(retained_bitmap);
        vm.DeleteGlobalReference(retained_canvas);
        vm.DeleteGlobalReference(retained_array);
        error = L"ART could not retain the Android software frame buffer.";
        return false;
    }
    vm.DeleteGlobalReference(bitmap_);
    vm.DeleteGlobalReference(canvas_);
    vm.DeleteGlobalReference(pixels_array_);
    vm.DeleteGlobalReference(pixel_buffer_);
    bitmap_ = retained_bitmap;
    canvas_ = retained_canvas;
    pixels_array_ = retained_array;
    pixel_buffer_ = nullptr;
    direct_pixels_ = nullptr;
    direct_validation_frames_ = -1;
    pixels_.resize(static_cast<std::size_t>(width) * height);
    width_ = width;
    height_ = height;

    // Optional fast path: a direct ByteBuffer over reused native storage so
    // Bitmap.copyPixelsToBuffer can write pixels without the Java int[]
    // round-trip. Creation uses only JNI slots verified elsewhere in this
    // file (FindClass=6, GetStaticMethodID=113, CallStaticObjectMethodA=116);
    // the address slot (230) is probed and strictly validated, and any
    // mismatch silently keeps the legacy int[] path.
    {
        using GetStaticMethod = void* (BIONIC_CALL *)(void*, void*, const char*, const char*);
        using CallStaticObject = void* (BIONIC_CALL *)(void*, void*, void*, const JValue*);
        const auto byte_count = static_cast<int>(static_cast<std::uint64_t>(width) * height *
                                                 sizeof(std::uint32_t));
        auto* buffer_class = FindClass(env, "java/nio/ByteBuffer");
        auto* allocate_direct = buffer_class
            ? winand::guest::MakeGuestJniFunction<GetStaticMethod>(table, 113)(
                  env, buffer_class, "allocateDirect", "(I)Ljava/nio/ByteBuffer;")
            : nullptr;
        JValue buffer_argument{};
        buffer_argument.value.i = byte_count;
        auto* buffer = allocate_direct
            ? winand::guest::MakeGuestJniFunction<CallStaticObject>(table, 116)(
                  env, buffer_class, allocate_direct, &buffer_argument)
            : nullptr;
        bool order_set = false;
        if (buffer && !HasException(env)) {
            // copyPixelsToBuffer writes in the buffer's byte order; the
            // default is BIG_ENDIAN, which would swap R/B relative to the
            // int[] path. Force native order so bytes stay B,G,R,A. The
            // buffer is only accepted if this succeeds.
            auto* order_class = FindClass(env, "java/nio/ByteOrder");
            auto* native_order = order_class
                ? winand::guest::MakeGuestJniFunction<GetStaticMethod>(table, 113)(
                      env, order_class, "nativeOrder", "()Ljava/nio/ByteOrder;")
                : nullptr;
            auto* set_order = GetMethod(env, buffer_class, "order",
                                        "(Ljava/nio/ByteOrder;)Ljava/nio/ByteBuffer;");
            JValue order_argument{};
            if (native_order && set_order) {
                order_argument.value.l = winand::guest::MakeGuestJniFunction<CallStaticObject>(table, 116)(
                    env, order_class, native_order, nullptr);
                if (order_argument.value.l && !HasException(env)) {
                    CallObject(env, buffer, set_order, &order_argument);
                    order_set = !HasException(env);
                }
            }
            if (HasException(env)) ClearException(env);
        }
        if (buffer && order_set && !HasException(env)) {
            using GetDirectBufferAddress = void* (BIONIC_CALL *)(void*, void*);
            const auto get_address = winand::guest::MakeGuestJniFunction<GetDirectBufferAddress>(table, 230);
            void* first = get_address(env, buffer);
            void* second = get_address(env, buffer);
            const auto address = reinterpret_cast<std::uintptr_t>(first);
            const bool plausible =
                first == second && first != nullptr && first != buffer &&
                address != static_cast<std::uintptr_t>(byte_count) &&
                (address & 0xfu) == 0 && address > 0x10000u &&
                !HasException(env);
            if (plausible) {
                pixel_buffer_ = vm.NewGlobalReference(buffer);
                direct_pixels_ = static_cast<std::uint32_t*>(first);
                if (!pixel_buffer_) direct_pixels_ = nullptr;
                else direct_validation_frames_ = 60;
            }
        }
        if (HasException(env)) ClearException(env);
    }
    return true;
}

bool ArtSoftwareRenderer::Render(JavaVmSession& vm, std::uint32_t width,
                                 std::uint32_t height, SoftwareFrame& frame,
                                 std::wstring& error) {
    return Draw(vm, width, height, frame, error, false);
}

bool ArtSoftwareRenderer::DrawHardware(JavaVmSession& vm, std::uint32_t width,
                                       std::uint32_t height,
                                       std::uint32_t& drawn_width,
                                       std::uint32_t& drawn_height,
                                       std::wstring& error) {
    drawn_width = drawn_height = 0;
    SoftwareFrame unused;
    if (!Draw(vm, width, height, unused, error, true)) return false;
    drawn_width = surface_width_;
    drawn_height = surface_height_;
    return true;
}

bool ArtSoftwareRenderer::Draw(JavaVmSession& vm, std::uint32_t width, std::uint32_t height,
                               SoftwareFrame& frame, std::wstring& error, bool hardware) {
    frame = {};
    if (!vm.env() || !vm.launcher_activity()) {
        error = L"The ART session has no resumed launcher Activity to render.";
        return false;
    }
    constexpr std::uint64_t max_pixels = 16'777'216;
    const std::uint64_t count = static_cast<std::uint64_t>(width) * height;
    if (!width || !height || width > 16'384 || height > 16'384 || count > max_pixels ||
        count > std::numeric_limits<std::size_t>::max() / sizeof(std::uint32_t)) {
        error = L"The Windows surface dimensions exceed the supported Android software frame size.";
        return false;
    }

    if (activity_generation_ != vm.activity_generation()) {
        Reset(vm);
        activity_generation_ = vm.activity_generation();
    }

    auto* env = vm.env();
    LocalFrame locals(env);
    if (!locals) {
        error = L"ART could not allocate JNI local references for the frame.";
        return false;
    }
    if (!CacheDecorView(vm, error)) return false;

    auto* view_class = FindClass(env, "android/view/View");
    auto* is_attached = view_class
        ? GetMethod(env, view_class, "isAttachedToWindow", "()Z") : nullptr;
    if (!view_class || !is_attached) {
        error = L"Android View attachment state is unavailable.";
        return false;
    }
    const bool attached = CallBoolean(env, decor_view_, is_attached, nullptr);
    if (FailOnJavaException(env, L"View.isAttachedToWindow", error)) return false;
    if (!attached) return true; // Do not draw until Android marks the decor tree attached.

    // This host has no vsync source, so Choreographer traversals never run;
    // the manual measure/layout/draw below substitutes for them. Force the
    // root (and its RenderNodes) invalid before drawing so HWUI re-records
    // display lists with current state (pressed/hover from input dispatch)
    // instead of replaying the stale recording.
    {
        auto* invalidate = GetMethod(env, view_class, "invalidate", "()V");
        if (invalidate) CallVoid(env, decor_view_, invalidate, nullptr);
        if (FailOnJavaException(env, L"View.invalidate", error)) return false;
    }

    // Resize tracking (hardware path): recreate the HWUI surface
    // immediately at the requested size so content relayouts and
    // redraws at the new size on this very frame -- the guest content
    // tracks the window continuously during a drag (like Android live
    // resize). The host drops any frame still reporting the old size
    // instead of presenting it offset, and the previous presented
    // frame stretches via composition until the correctly-sized frame
    // lands (one frame later at most).
    if (hardware && surface_ && (surface_width_ != width || surface_height_ != height))
        ReleaseSurface(vm);
    const std::uint32_t draw_width = width;
    const std::uint32_t draw_height = height;

    if (!hardware && !Resize(vm, draw_width, draw_height, error)) return false;

    const auto* table = *static_cast<void***>(env);
    using GetStaticMethod = void* (BIONIC_CALL *)(void*, void*, const char*, const char*);
    using CallStaticInt = int (BIONIC_CALL *)(void*, void*, void*, const JValue*);
    using GetIntArrayRegion = void (BIONIC_CALL *)(void*, void*, int, int, int*);

    auto* measure_spec = FindClass(env, "android/view/View$MeasureSpec");
    auto* make_spec = measure_spec
        ? winand::guest::MakeGuestJniFunction<GetStaticMethod>(table, 113)(env, measure_spec,
            "makeMeasureSpec", "(II)I") : nullptr;
    auto* measure = view_class ? GetMethod(env, view_class, "measure", "(II)V") : nullptr;
    auto* layout = view_class ? GetMethod(env, view_class, "layout", "(IIII)V") : nullptr;
    auto* draw = view_class
        ? GetMethod(env, view_class, "draw", "(Landroid/graphics/Canvas;)V") : nullptr;
    auto* bitmap_class = hardware ? nullptr : FindClass(env, "android/graphics/Bitmap");
    auto* get_pixels = bitmap_class ? GetMethod(env, bitmap_class, "getPixels",
        "([IIIIIII)V") : nullptr;
    const int exact_mode = 0x40000000;
    JValue measure_arguments[2]{};
    measure_arguments[0].value.i = static_cast<int>(draw_width);
    measure_arguments[1].value.i = exact_mode;
    const auto call_static_int = winand::guest::MakeGuestJniFunction<CallStaticInt>(table, 131);
    const int width_spec = make_spec
        ? call_static_int(env, measure_spec, make_spec, measure_arguments) : 0;
    if (FailOnJavaException(env, L"View.MeasureSpec.makeMeasureSpec(width)", error))
        return false;
    measure_arguments[0].value.i = static_cast<int>(draw_height);
    measure_arguments[1].value.i = exact_mode;
    const int height_spec = make_spec
        ? call_static_int(env, measure_spec, make_spec, measure_arguments) : 0;
    if (FailOnJavaException(env, L"View.MeasureSpec.makeMeasureSpec(height)", error))
        return false;
    JValue measure_call[2]{};
    measure_call[0].value.i = width_spec;
    measure_call[1].value.i = height_spec;
    if (measure) CallVoid(env, decor_view_, measure, measure_call);
    if (FailOnJavaException(env, L"View.measure", error)) return false;
    JValue layout_call[4]{};
    layout_call[2].value.i = static_cast<int>(draw_width);
    layout_call[3].value.i = static_cast<int>(draw_height);
    if (layout) CallVoid(env, decor_view_, layout, layout_call);
    if (FailOnJavaException(env, L"View.layout", error)) return false;
    if (hardware) {
        // Surface's HWUI context owns the RenderNode and HardwareRenderer.
        // EGL consumes the host back buffer instead of dequeuing Bitmap pixels.
        // (Surface recreation for settled size changes already happened
        // above; remaining size mismatch draws into the existing surface.)
        auto* surface_class = FindClass(env, "android/view/Surface");
        if (!surface_class || !draw) return false;
        if (!surface_) {
            using New = void* (BIONIC_CALL *)(void*, void*, void*, const JValue*);
            const auto create = winand::guest::MakeGuestJniFunction<New>(table, 30);
            auto* texture_class = FindClass(env, "android/graphics/SurfaceTexture");
            auto* init = texture_class ? GetMethod(env, texture_class, "<init>", "(Z)V") : nullptr;
            JValue args[2]{};
            auto* texture = init ? create(env, texture_class, init, args) : nullptr;
            if (FailOnJavaException(env, L"SurfaceTexture", error) || !texture) return false;
            surface_texture_ = vm.NewGlobalReference(texture);
            auto* resize = GetMethod(env, texture_class, "setDefaultBufferSize", "(II)V");
            args[0].value.i = static_cast<int>(draw_width);
            args[1].value.i = static_cast<int>(draw_height);
            if (resize) CallVoid(env, texture, resize, args);
            if (FailOnJavaException(env, L"setDefaultBufferSize", error) || !resize) return false;
            init = GetMethod(env, surface_class, "<init>", "(Landroid/graphics/SurfaceTexture;)V");
            args[0].value.l = texture;
            auto* surface = init ? create(env, surface_class, init, args) : nullptr;
            if (FailOnJavaException(env, L"Surface", error) || !surface) return false;
            surface_ = vm.NewGlobalReference(surface);
            if (!surface_ || !surface_texture_) return false;
            surface_width_ = draw_width;
            surface_height_ = draw_height;
        }
        auto* lock = GetMethod(env, surface_class, "lockHardwareCanvas", "()Landroid/graphics/Canvas;");
        auto* canvas = lock ? CallObject(env, surface_, lock, nullptr) : nullptr;
        if (FailOnJavaException(env, L"lockHardwareCanvas", error) || !canvas) return false;
        JValue args[1]{};
        args[0].value.l = canvas;
        CallVoid(env, decor_view_, draw, args);
        if (FailOnJavaException(env, L"View.draw(HardwareCanvas)", error)) return false;
        auto* post = GetMethod(env, surface_class, "unlockCanvasAndPost", "(Landroid/graphics/Canvas;)V");
        if (post) CallVoid(env, surface_, post, args);
        if (FailOnJavaException(env, L"unlockCanvasAndPost", error) || !post) return false;
        return true;
    }
    JValue draw_call[1]{};
    draw_call[0].value.l = canvas_;
    if (draw) CallVoid(env, decor_view_, draw, draw_call);
    if (FailOnJavaException(env, L"View.draw", error)) return false;
    if (!make_spec || !measure || !layout || !draw) {
        error = L"Android View rendering is missing a required framework method.";
        return false;
    }

    const std::uint32_t* frame_pixels = pixels_.data();
    bool direct_copied = false;
    if (pixel_buffer_ && direct_pixels_) {
        // Fast path: copyPixelsToBuffer writes straight into the reused
        // native storage behind the direct ByteBuffer.
        auto* copy_pixels = GetMethod(env, bitmap_class, "copyPixelsToBuffer",
                                      "(Ljava/nio/Buffer;)V");
        auto* buffer_class = copy_pixels ? FindClass(env, "java/nio/ByteBuffer") : nullptr;
        auto* clear = buffer_class
            ? GetMethod(env, buffer_class, "clear", "()Ljava/nio/Buffer;")
            : nullptr;
        if (copy_pixels && clear) {
            CallObject(env, pixel_buffer_, clear, nullptr);
            if (!HasException(env)) {
                JValue copy_argument{};
                copy_argument.value.l = pixel_buffer_;
                CallVoid(env, bitmap_, copy_pixels, &copy_argument);
                direct_copied = !HasException(env);
                if (HasException(env)) ClearException(env);
            } else {
                ClearException(env);
            }
        }
        if (direct_copied) {
            frame_pixels = direct_pixels_;
        } else {
            direct_pixels_ = nullptr;
            vm.DeleteGlobalReference(pixel_buffer_);
            pixel_buffer_ = nullptr;
            direct_validation_frames_ = 0;
        }
    }
    // While validation is pending, also produce the legacy copy for this
    // frame and compare discriminating samples (R != B). A mismatch means
    // copyPixelsToBuffer's byte order differs on this ART build; the fast
    // path is then disabled permanently and the legacy result is used.
    const bool validating = direct_copied && direct_validation_frames_ > 0;
    if (frame_pixels == pixels_.data() || validating) {
        JValue pixel_arguments[7]{};
        pixel_arguments[0].value.l = pixels_array_;
        pixel_arguments[2].value.i = static_cast<int>(width);
        pixel_arguments[5].value.i = static_cast<int>(width);
        pixel_arguments[6].value.i = static_cast<int>(height);
        if (!get_pixels) {
            error = L"Android View rendering is missing a required framework method.";
            return false;
        }
        CallVoid(env, bitmap_, get_pixels, pixel_arguments);
        if (FailOnJavaException(env, L"Bitmap.getPixels", error)) return false;
        winand::guest::MakeGuestJniFunction<GetIntArrayRegion>(table, 203)(env, pixels_array_, 0,
            static_cast<int>(count), reinterpret_cast<int*>(pixels_.data()));
        if (HasException(env)) {
            ClearException(env);
            error = L"ART could not copy the Android bitmap pixels into the Windows frame buffer.";
            return false;
        }
    }
    if (validating) {
        // Both buffers hold this frame's pixels. uint32 values must match
        // exactly; any sampled mismatch (only counting pixels where a
        // swap would be visible) rejects the fast path.
        bool discriminating = false;
        bool mismatch = false;
        const std::uint32_t step = count > 65536 ? count / 65536 : 1;
        for (std::uint64_t index = 0; index < count; index += step) {
            const std::uint32_t legacy = pixels_[static_cast<std::size_t>(index)];
            const std::uint32_t direct = direct_pixels_[index];
            const std::uint32_t red = (legacy >> 16) & 0xffu;
            const std::uint32_t blue = legacy & 0xffu;
            if (red == blue) continue;
            discriminating = true;
            if (direct != legacy) { mismatch = true; break; }
        }
        if (mismatch) {
            std::fprintf(stderr,
                "[WinAnd software] copyPixelsToBuffer byte order mismatch; "
                "disabling direct-buffer fast path\n");
            std::fflush(stderr);
            direct_pixels_ = nullptr;
            vm.DeleteGlobalReference(pixel_buffer_);
            pixel_buffer_ = nullptr;
            direct_validation_frames_ = 0;
            frame_pixels = pixels_.data();
        } else if (discriminating) {
            direct_validation_frames_ = -1;
            std::fprintf(stderr,
                "[WinAnd software] copyPixelsToBuffer direct-buffer path validated\n");
            std::fflush(stderr);
        } else if (--direct_validation_frames_ <= 0) {
            // No discriminating pixel seen; accept rather than loop forever.
            direct_validation_frames_ = -1;
        }
    }
    static_assert(std::endian::native == std::endian::little);
    frame.pixels = frame_pixels;
    frame.byte_count = count * sizeof(std::uint32_t);
    frame.width = width;
    frame.height = height;
    frame.row_bytes = width * sizeof(std::uint32_t);
    return true;
}

} // namespace winand::runtime
