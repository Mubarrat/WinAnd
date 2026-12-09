#include <windows.h>

#include "art_software_renderer.h"
#include "art_vm_startup.h"
#include "encoding.h"

#include <bit>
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
    } value;
};

static_assert(sizeof(JValue) == sizeof(void*));
static_assert(JValue{}.value.l == nullptr);

class LocalFrame final {
public:
    explicit LocalFrame(void* env) : env_(env) {
        const auto* table = *static_cast<void***>(env_);
        using Push = int (BIONIC_CALL *)(void*, int);
        active_ = reinterpret_cast<Push>(table[19])(env_, 48) == 0;
    }

    ~LocalFrame() {
        if (!active_) return;
        const auto* table = *static_cast<void***>(env_);
        using Pop = void* (BIONIC_CALL *)(void*, void*);
        reinterpret_cast<Pop>(table[20])(env_, nullptr);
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
    return reinterpret_cast<Check>(table[228])(env) != 0;
}

void ClearException(void* env) {
    const auto* table = *static_cast<void***>(env);
    using Clear = void (BIONIC_CALL *)(void*);
    reinterpret_cast<Clear>(table[17])(env);
}

std::wstring FormatJavaExceptionStack(void* env, void* throwable) {
    const auto* table = *static_cast<void***>(env);
    using FindClass = void* (BIONIC_CALL *)(void*, const char*);
    using GetStaticMethod = void* (BIONIC_CALL *)(void*, void*, const char*, const char*);
    using CallStaticObject = void* (BIONIC_CALL *)(void*, void*, void*, const void*);
    using GetChars = const char* (BIONIC_CALL *)(void*, void*, unsigned char*);
    using ReleaseChars = void (BIONIC_CALL *)(void*, void*, const char*);
    using DeleteReference = void (BIONIC_CALL *)(void*, void*);

    const auto find_class = reinterpret_cast<FindClass>(table[6]);
    const auto get_static_method = reinterpret_cast<GetStaticMethod>(table[113]);
    const auto call_static_object = reinterpret_cast<CallStaticObject>(table[116]);
    const auto delete_reference = reinterpret_cast<DeleteReference>(table[23]);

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
        const auto* chars = reinterpret_cast<GetChars>(table[169])(env, text, nullptr);
        if (chars) {
            result = winand::decode_text(chars);
            reinterpret_cast<ReleaseChars>(table[170])(env, text, chars);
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

    const auto clear = reinterpret_cast<Clear>(table[17]);
    const auto delete_reference = reinterpret_cast<DeleteReference>(table[23]);
    auto* exception = reinterpret_cast<GetException>(table[15])(env);
    clear(env);
    if (!exception) return {};
    auto* diagnostic_exception = reinterpret_cast<NewLocalReference>(table[25])(
        env, exception);
    clear(env);

    const auto get_class = reinterpret_cast<GetClass>(table[31]);
    const auto get_method = reinterpret_cast<GetMethod>(table[33]);
    const auto call_object = reinterpret_cast<CallObject>(table[36]);
    std::wstring detail;
    for (unsigned depth = 0; exception && depth < 8; ++depth) {
        auto* type = get_class(env, exception);
        auto* to_string = type
            ? get_method(env, type, "toString", "()Ljava/lang/String;") : nullptr;
        auto* text = to_string ? call_object(env, exception, to_string, nullptr) : nullptr;
        const auto* chars = text
            ? reinterpret_cast<GetChars>(table[169])(env, text, nullptr) : nullptr;
        if (chars) {
            if (!detail.empty()) detail += L"; caused by ";
            detail += winand::decode_text(chars);
            reinterpret_cast<ReleaseChars>(table[170])(env, text, chars);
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
        if (reinterpret_cast<Throw>(table[13])(env, diagnostic_exception) == 0) {
            reinterpret_cast<DescribeException>(table[16])(env);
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
    error.append(L" raised a Java exception during software rendering.");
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
    return reinterpret_cast<Find>(table[6])(env, name);
}

void* GetMethod(void* env, void* type, const char* name, const char* signature) {
    const auto* table = *static_cast<void***>(env);
    using Get = void* (BIONIC_CALL *)(void*, void*, const char*, const char*);
    return reinterpret_cast<Get>(table[33])(env, type, name, signature);
}

void* CallObject(void* env, void* instance, void* method, const JValue* arguments) {
    const auto* table = *static_cast<void***>(env);
    using Call = void* (BIONIC_CALL *)(void*, void*, void*, const JValue*);
    return reinterpret_cast<Call>(table[36])(env, instance, method, arguments);
}

void CallVoid(void* env, void* instance, void* method, const JValue* arguments) {
    const auto* table = *static_cast<void***>(env);
    using Call = void (BIONIC_CALL *)(void*, void*, void*, const JValue*);
    reinterpret_cast<Call>(table[63])(env, instance, method, arguments);
}

bool CallBoolean(void* env, void* instance, void* method, const JValue* arguments) {
    const auto* table = *static_cast<void***>(env);
    using Call = unsigned char (BIONIC_CALL *)(void*, void*, void*, const JValue*);
    return reinterpret_cast<Call>(table[39])(env, instance, method, arguments) != 0;
}

} // namespace

void ArtSoftwareRenderer::Reset(JavaVmSession& vm) noexcept {
    if (attached_ && window_manager_ && decor_view_ && vm.env()) {
        const auto* table = *static_cast<void***>(vm.env());
        using Find = void* (BIONIC_CALL *)(void*, const char*);
        using GetMethod = void* (BIONIC_CALL *)(void*, void*, const char*, const char*);
        using CallVoidMethod = void (BIONIC_CALL *)(void*, void*, void*, const void*);
        using ExceptionCheck = unsigned char (BIONIC_CALL *)(void*);
        using ExceptionClear = void (BIONIC_CALL *)(void*);
        auto* type = reinterpret_cast<Find>(table[6])(vm.env(), "android/view/WindowManager");
        auto* remove = type ? reinterpret_cast<GetMethod>(table[33])(
            vm.env(), type, "removeViewImmediate", "(Landroid/view/View;)V") : nullptr;
        JValue arguments[1]{};
        arguments[0].value.l = decor_view_;
        if (remove) reinterpret_cast<CallVoidMethod>(table[63])(
            vm.env(), window_manager_, remove, arguments);
        if (reinterpret_cast<ExceptionCheck>(table[228])(vm.env()))
            reinterpret_cast<ExceptionClear>(table[17])(vm.env());
    }
    vm.DeleteGlobalReference(window_manager_);
    vm.DeleteGlobalReference(decor_view_);
    vm.DeleteGlobalReference(bitmap_);
    vm.DeleteGlobalReference(canvas_);
    vm.DeleteGlobalReference(pixels_array_);
    window_manager_ = nullptr;
    decor_view_ = nullptr;
    bitmap_ = nullptr;
    canvas_ = nullptr;
    pixels_array_ = nullptr;
    pixels_.clear();
    width_ = 0;
    height_ = 0;
    activity_generation_ = 0;
    attached_ = false;
}

bool ArtSoftwareRenderer::AttachDecorView(JavaVmSession& vm, void* window, void* decor_view,
                                         std::wstring& error) {
    auto* env = vm.env();
    LocalFrame locals(env);
    if (!locals) {
        error = L"ART could not allocate JNI local references for the Android window root.";
        return false;
    }

    const auto* table = *static_cast<void***>(env);
    using RegisterNatives = int (BIONIC_CALL *)(void*, void*, const NativeMethod*, int);
    using GetField = void* (BIONIC_CALL *)(void*, void*, const char*, const char*);
    using SetIntField = void (BIONIC_CALL *)(void*, void*, void*, int);
    using CallVoidMethod = void (BIONIC_CALL *)(void*, void*, void*, const void*);
    using ExceptionCheck = unsigned char (BIONIC_CALL *)(void*);

    const auto fail = [&](std::wstring_view operation) {
        error.assign(L"Android ");
        error.append(operation);
        error.append(L" failed while attaching the Activity DecorView.");
        if (reinterpret_cast<ExceptionCheck>(table[228])(env)) {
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
        const int registered = reinterpret_cast<RegisterNatives>(table[215])(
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
    auto* window_class = FindClass(env, "android/view/Window");
    auto* get_attributes = window_class
        ? GetMethod(env, window_class, "getAttributes",
            "()Landroid/view/WindowManager$LayoutParams;") : nullptr;
    auto* attributes = get_attributes
        ? CallObject(env, window, get_attributes, nullptr) : nullptr;
    auto* layout_params = FindClass(env, "android/view/WindowManager$LayoutParams");
    auto* flags_field = layout_params
        ? reinterpret_cast<GetField>(table[94])(env, layout_params, "flags", "I") : nullptr;
    if (HasException(env) || !window_manager || !attributes || !layout_params || !flags_field)
        return fail(L"WindowManager layout setup");

    // This renderer is explicitly the software fallback. Prevent ViewRootImpl from
    // creating a ThreadedRenderer that cannot present into the Win32 swap chain.
    constexpr int hardware_accelerated_flag = 0x01000000;
    const int flags = reinterpret_cast<int (BIONIC_CALL *)(void*, void*, void*)>(table[100])(
        env, attributes, flags_field);
    reinterpret_cast<SetIntField>(table[109])(env, attributes, flags_field,
        flags & ~hardware_accelerated_flag);

    auto* view_manager_class = FindClass(env, "android/view/ViewManager");
    auto* add_view = view_manager_class
        ? GetMethod(env, view_manager_class, "addView",
            "(Landroid/view/View;Landroid/view/ViewGroup$LayoutParams;)V") : nullptr;
    if (HasException(env) || !view_manager_class || !add_view)
        return fail(L"WindowManager.addView lookup");
    JValue add_arguments[2]{};
    add_arguments[0].value.l = decor_view;
    add_arguments[1].value.l = attributes;
    reinterpret_cast<CallVoidMethod>(table[63])(
        env, window_manager, add_view, add_arguments);
    if (HasException(env)) return fail(L"WindowManager.addView");

    window_manager_ = vm.NewGlobalReference(window_manager);
    if (!window_manager_) {
        vm.DeleteGlobalReference(window_manager_);
        window_manager_ = nullptr;
        error = L"ART could not retain the WindowManager for the attached Activity window.";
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
    if (!AttachDecorView(vm, window, decor, error)) {
        vm.DeleteGlobalReference(decor_view_);
        decor_view_ = nullptr;
        return false;
    }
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
        ? reinterpret_cast<GetStaticField>(table[144])(env, config_class, "ARGB_8888",
            "Landroid/graphics/Bitmap$Config;") : nullptr;
    auto* config = config_field
        ? reinterpret_cast<GetStaticObject>(table[145])(env, config_class, config_field) : nullptr;
    auto* bitmap_class = FindClass(env, "android/graphics/Bitmap");
    auto* create_bitmap = bitmap_class
        ? reinterpret_cast<GetStaticMethod>(table[113])(env, bitmap_class, "createBitmap",
            "(IILandroid/graphics/Bitmap$Config;)Landroid/graphics/Bitmap;") : nullptr;
    JValue bitmap_arguments[3]{};
    bitmap_arguments[0].value.i = static_cast<int>(width);
    bitmap_arguments[1].value.i = static_cast<int>(height);
    bitmap_arguments[2].value.l = config;
    auto* bitmap = create_bitmap
        ? reinterpret_cast<CallStaticObject>(table[116])(env, bitmap_class, create_bitmap,
            bitmap_arguments) : nullptr;
    auto* canvas_class = FindClass(env, "android/graphics/Canvas");
    auto* canvas_constructor = canvas_class
        ? GetMethod(env, canvas_class, "<init>", "(Landroid/graphics/Bitmap;)V") : nullptr;
    JValue canvas_arguments[1]{};
    canvas_arguments[0].value.l = bitmap;
    auto* canvas = canvas_constructor
        ? reinterpret_cast<NewObject>(table[30])(env, canvas_class, canvas_constructor,
            canvas_arguments) : nullptr;
    const auto pixel_count = static_cast<int>(static_cast<std::uint64_t>(width) * height);
    auto* pixels_array = reinterpret_cast<NewIntArray>(table[179])(env, pixel_count);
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
    bitmap_ = retained_bitmap;
    canvas_ = retained_canvas;
    pixels_array_ = retained_array;
    pixels_.resize(static_cast<std::size_t>(width) * height);
    width_ = width;
    height_ = height;
    return true;
}

bool ArtSoftwareRenderer::Render(JavaVmSession& vm, std::uint32_t width,
                                 std::uint32_t height, SoftwareFrame& frame,
                                 std::wstring& error) {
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
    if (!attached) return true; // Wait for the ViewRootImpl traversal to attach Compose content.

    if (!Resize(vm, width, height, error)) return false;

    const auto* table = *static_cast<void***>(env);
    using GetStaticMethod = void* (BIONIC_CALL *)(void*, void*, const char*, const char*);
    using CallStaticInt = int (BIONIC_CALL *)(void*, void*, void*, const JValue*);
    using GetIntArrayRegion = void (BIONIC_CALL *)(void*, void*, int, int, int*);

    auto* measure_spec = FindClass(env, "android/view/View$MeasureSpec");
    auto* make_spec = measure_spec
        ? reinterpret_cast<GetStaticMethod>(table[113])(env, measure_spec,
            "makeMeasureSpec", "(II)I") : nullptr;
    auto* measure = view_class ? GetMethod(env, view_class, "measure", "(II)V") : nullptr;
    auto* layout = view_class ? GetMethod(env, view_class, "layout", "(IIII)V") : nullptr;
    auto* draw = view_class
        ? GetMethod(env, view_class, "draw", "(Landroid/graphics/Canvas;)V") : nullptr;
    auto* bitmap_class = FindClass(env, "android/graphics/Bitmap");
    auto* get_pixels = bitmap_class ? GetMethod(env, bitmap_class, "getPixels",
        "([IIIIIII)V") : nullptr;
    const int exact_mode = 0x40000000;
    JValue measure_arguments[2]{};
    measure_arguments[0].value.i = static_cast<int>(width);
    measure_arguments[1].value.i = exact_mode;
    const auto call_static_int = reinterpret_cast<CallStaticInt>(table[131]);
    const int width_spec = make_spec
        ? call_static_int(env, measure_spec, make_spec, measure_arguments) : 0;
    if (FailOnJavaException(env, L"View.MeasureSpec.makeMeasureSpec(width)", error))
        return false;
    measure_arguments[0].value.i = static_cast<int>(height);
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
    layout_call[2].value.i = static_cast<int>(width);
    layout_call[3].value.i = static_cast<int>(height);
    if (layout) CallVoid(env, decor_view_, layout, layout_call);
    if (FailOnJavaException(env, L"View.layout", error)) return false;
    JValue draw_call[1]{};
    draw_call[0].value.l = canvas_;
    if (draw) CallVoid(env, decor_view_, draw, draw_call);
    if (FailOnJavaException(env, L"View.draw", error)) return false;
    JValue pixel_arguments[7]{};
    pixel_arguments[0].value.l = pixels_array_;
    pixel_arguments[2].value.i = static_cast<int>(width);
    pixel_arguments[5].value.i = static_cast<int>(width);
    pixel_arguments[6].value.i = static_cast<int>(height);
    if (get_pixels) CallVoid(env, bitmap_, get_pixels, pixel_arguments);
    if (FailOnJavaException(env, L"Bitmap.getPixels", error)) return false;
    if (!make_spec || !measure || !layout || !draw || !get_pixels) {
        error = L"Android View rendering is missing a required framework method.";
        return false;
    }
    reinterpret_cast<GetIntArrayRegion>(table[203])(env, pixels_array_, 0,
        static_cast<int>(count), reinterpret_cast<int*>(pixels_.data()));
    if (HasException(env)) {
        ClearException(env);
        error = L"ART could not copy the Android bitmap pixels into the Windows frame buffer.";
        return false;
    }
    static_assert(std::endian::native == std::endian::little);
    frame.pixels = pixels_.data();
    frame.byte_count = count * sizeof(std::uint32_t);
    frame.width = width;
    frame.height = height;
    frame.row_bytes = width * sizeof(std::uint32_t);
    return true;
}

} // namespace winand::runtime
