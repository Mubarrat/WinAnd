#include <windows.h>

#include "art_input_dispatcher.h"
#include "art_input_mapping.h"
#include "art_vm_startup.h"
#include "winand/jni_guest_dispatch.h"

#include <array>
#include <cstdint>
#include <cstdio>

namespace winand::runtime {
namespace {

struct JValue {
    union {
        void* l = nullptr;
        unsigned char z;
        int i;
        float f;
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
        active_ = winand::guest::MakeGuestJniFunction<Push>(table, 19)(env_, 64) == 0;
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

void* GetStaticMethod(void* env, void* type, const char* name, const char* signature) {
    const auto* table = *static_cast<void***>(env);
    using Get = void* (BIONIC_CALL *)(void*, void*, const char*, const char*);
    return winand::guest::MakeGuestJniFunction<Get>(table, 113)(env, type, name, signature);
}

void* NewObject(void* env, void* type, void* constructor, const JValue* arguments) {
    const auto* table = *static_cast<void***>(env);
    using New = void* (BIONIC_CALL *)(void*, void*, void*, const JValue*);
    return winand::guest::MakeGuestJniFunction<New>(table, 30)(env, type, constructor, arguments);
}

void CallVoid(void* env, void* instance, void* method, const JValue* arguments) {
    const auto* table = *static_cast<void***>(env);
    using Call = void (BIONIC_CALL *)(void*, void*, void*, const JValue*);
    winand::guest::MakeGuestJniFunction<Call>(table, 63)(env, instance, method, arguments);
}

void* CallStaticObject(void* env, void* type, void* method, const JValue* arguments) {
    const auto* table = *static_cast<void***>(env);
    using Call = void* (BIONIC_CALL *)(void*, void*, void*, const JValue*);
    return winand::guest::MakeGuestJniFunction<Call>(table, 116)(env, type, method, arguments);
}

void* CallObject(void* env, void* instance, void* method, const JValue* arguments) {
    const auto* table = *static_cast<void***>(env);
    using Call = void* (BIONIC_CALL *)(void*, void*, void*, const JValue*);
    return winand::guest::MakeGuestJniFunction<Call>(table, 36)(env, instance, method, arguments);
}

bool CallBoolean(void* env, void* instance, void* method, const JValue* arguments) {
    const auto* table = *static_cast<void***>(env);
    using Call = unsigned char (BIONIC_CALL *)(void*, void*, void*, const JValue*);
    return winand::guest::MakeGuestJniFunction<Call>(table, 39)(env, instance, method, arguments) != 0;
}

std::uint64_t UptimeMillis() noexcept {
    using QueryPrecise = VOID (WINAPI*)(PULONGLONG);
    static const auto precise = []() -> QueryPrecise {
        const auto kernelbase = ::GetModuleHandleW(L"kernelbase.dll");
        return kernelbase ? reinterpret_cast<QueryPrecise>(
            ::GetProcAddress(kernelbase, "QueryUnbiasedInterruptTimePrecise")) : nullptr;
    }();
    ULONGLONG ticks = 0;
    if (precise) precise(&ticks);
    else ::QueryUnbiasedInterruptTime(&ticks);
    return static_cast<std::uint64_t>(ticks / 10'000);
}

bool FinishCall(void* env, std::wstring& error, const wchar_t* message) {
    if (!HasException(env)) return true;
    ClearException(env);
    error = message;
    return false;
}
void* CurrentViewRoot(void* env, void* activity, void*& decor, std::wstring& error) {
    decor = nullptr;
    auto* activity_class = FindClass(env, "android/app/Activity");
    auto* get_window = activity_class
        ? GetMethod(env, activity_class, "getWindow", "()Landroid/view/Window;") : nullptr;
    auto* window = get_window ? CallObject(env, activity, get_window, nullptr) : nullptr;
    if (!FinishCall(env, error, L"Android could not get the launcher Activity window.") ||
        !activity_class || !get_window || !window) {
        if (error.empty()) error = L"The launcher Activity window is unavailable.";
        return nullptr;
    }

    auto* window_class = FindClass(env, "android/view/Window");
    auto* get_decor = window_class
        ? GetMethod(env, window_class, "getDecorView", "()Landroid/view/View;") : nullptr;
    auto* decor_view = get_decor ? CallObject(env, window, get_decor, nullptr) : nullptr;
    if (!FinishCall(env, error, L"Android could not get the launcher DecorView.") ||
        !window_class || !get_decor || !decor_view) {
        if (error.empty()) error = L"The launcher Activity DecorView is unavailable.";
        return nullptr;
    }
    decor = decor_view;

    auto* view_class = FindClass(env, "android/view/View");
    auto* get_root = view_class
        ? GetMethod(env, view_class, "getViewRootImpl", "()Landroid/view/ViewRootImpl;") : nullptr;
    auto* root = get_root ? CallObject(env, decor_view, get_root, nullptr) : nullptr;
    if (!FinishCall(env, error, L"Android could not get the attached ViewRootImpl.") ||
        !view_class || !get_root || !root) {
        if (error.empty()) error = L"The launcher DecorView has no attached ViewRootImpl.";
        return nullptr;
    }
    return root;
}

bool HasViewRootInputPipeline(void* env, void* root, std::wstring& error) {
    const auto* table = *static_cast<void***>(env);
    auto* root_class = FindClass(env, "android/view/ViewRootImpl");
    auto* view_field = root_class
        ? winand::guest::MakeGuestJniFunction<void* (BIONIC_CALL *)(void*, void*, const char*, const char*)>(
            table, 94)(env, root_class, "mView", "Landroid/view/View;")
        : nullptr;
    auto* view = view_field
        ? winand::guest::MakeGuestJniFunction<void* (BIONIC_CALL *)(void*, void*, void*)>(
            table, 95)(env, root, view_field)
        : nullptr;
    if (!FinishCall(env, error, L"Android ViewRootImpl content view inspection failed."))
        return false;
    return view != nullptr;
}

bool DispatchToDecor(void* env, void* decor, void* event, const char* method_name,
                     const char* signature, std::wstring& error, bool* handled = nullptr) {
    auto* view_class = FindClass(env, "android/view/View");
    auto* dispatch = view_class ? GetMethod(env, view_class, method_name, signature) : nullptr;
    if (!dispatch || !decor) {
        if (HasException(env)) ClearException(env);
        error = L"Android DecorView input dispatch is unavailable.";
        return false;
    }
    JValue arguments[1]{};
    arguments[0].value.l = event;
    const bool consumed = CallBoolean(env, decor, dispatch, arguments);
    if (handled) *handled = consumed;
    return FinishCall(env, error, L"Android DecorView input dispatch raised a Java exception.");
}

bool QueueInputEvent(JavaVmSession& vm, void* root, void* event,
                     bool& used_view_root_raw_dispatch, std::wstring& error) {
    used_view_root_raw_dispatch = false;
    auto* env = vm.env();
    const auto* table = *static_cast<void***>(env);
    auto* root_class = FindClass(env, "android/view/ViewRootImpl");
    auto* dispatch = root_class
        ? GetMethod(env, root_class, "dispatchInputEvent", "(Landroid/view/InputEvent;)V")
        : nullptr;
    auto* handler_field = root_class
        ? winand::guest::MakeGuestJniFunction<void* (BIONIC_CALL *)(void*, void*, const char*, const char*)>(table, 94)(env, root_class, "mHandler", "Landroid/view/ViewRootImpl$ViewRootHandler;")
        : nullptr;
    auto* input_receiver_field = root_class
        ? winand::guest::MakeGuestJniFunction<void* (BIONIC_CALL *)(void*, void*, const char*, const char*)>(table, 94)(env, root_class, "mInputEventReceiver",
                "Landroid/view/ViewRootImpl$WindowInputEventReceiver;")
        : nullptr;
    auto* input_receiver = input_receiver_field
        ? winand::guest::MakeGuestJniFunction<void* (BIONIC_CALL *)(void*, void*, void*)>(table, 95)(env, root, input_receiver_field)
        : nullptr;
    auto* handler = handler_field
        ? winand::guest::MakeGuestJniFunction<void* (BIONIC_CALL *)(void*, void*, void*)>(table, 95)(env, root, handler_field)
        : nullptr;
    auto* handler_class = handler ? FindClass(env, "android/os/Handler") : nullptr;
    auto* has_messages = handler_class
        ? GetMethod(env, handler_class, "hasMessages", "(I)Z") : nullptr;
    if (!FinishCall(env, error, L"Android ViewRootImpl input dispatch is unavailable.") ||
        !root_class || !dispatch || !handler || !handler_class || !has_messages ||
        !input_receiver_field) {
        if (error.empty()) error = L"Android ViewRootImpl's input queue is unavailable.";
        return false;
    }
    if (!input_receiver) {
        // Keep Android's compatibility processing and ViewRootImpl stages even
        // when WindowSession has not supplied a native InputChannel.
        auto* process_raw = GetMethod(env, root_class, "processRawInputEvent",
            "(Landroid/view/InputEvent;)V");
        if (!process_raw || HasException(env)) {
            if (HasException(env)) ClearException(env);
            error = L"Android ViewRootImpl raw-input dispatch is unavailable.";
            return false;
        }
        JValue raw_arguments[1]{};
        raw_arguments[0].value.l = event;
        CallVoid(env, root, process_raw, raw_arguments);
        if (!FinishCall(env, error,
                L"Android ViewRootImpl raw-input dispatch raised a Java exception."))
            return false;
        used_view_root_raw_dispatch = true;
        return true;
    }
    // dispatchInputEvent posts MSG_DISPATCH_INPUT_EVENT. Pump other already
    // due main-Looper work until that exact handler message is delivered.
    JValue arguments[1]{};
    arguments[0].value.l = event;
    CallVoid(env, root, dispatch, arguments);
    if (!FinishCall(env, error, L"Android rejected an input event in ViewRootImpl.")) return false;
    constexpr int dispatch_input_event = 7;
    constexpr int max_looper_messages = 32;
    for (int index = 0; index < max_looper_messages; ++index) {
        JValue has_message_arguments[1]{};
        has_message_arguments[0].value.i = dispatch_input_event;
        const bool pending = CallBoolean(env, handler, has_messages, has_message_arguments);
        if (!FinishCall(env, error, L"Android ViewRootImpl input queue inspection failed."))
            return false;
        if (!pending) return true;
        if (!vm.PumpMainLooper(error)) return false;
    }
    JValue has_message_arguments[1]{};
    has_message_arguments[0].value.i = dispatch_input_event;
    const bool pending = CallBoolean(env, handler, has_messages, has_message_arguments);
    if (!FinishCall(env, error, L"Android ViewRootImpl input queue inspection failed."))
        return false;
    if (pending) {
        error = L"Android main Looper did not reach the ViewRootImpl input dispatch message.";
        return false;
    }
    return true;
}
void Recycle(void* env, void* event, void* event_class) {
    if (!event) return;
    auto* recycle = GetMethod(env, event_class, "recycle", "()V");
    if (recycle) CallVoid(env, event, recycle, nullptr);
    if (HasException(env)) ClearException(env);
}

} // namespace

bool ArtInputDispatcher::Dispatch(JavaVmSession& vm, const WinAndInputV1& input,
                                  std::wstring& error) {
    last_used_view_root_raw_dispatch_ = false;
    last_event_dispatched_ = false;
    hover_actions_ = 0;
    handled_hover_actions_ = 0;
    switch (input.kind) {
    case WinAndInputKindV1::PointerMove:
        if (!DispatchPointer(vm, input, error)) return false;
        // The first sample both enters the window and positions the pointer.
        // Deliver that move even if Windows immediately follows it with a leave.
        return !(hover_actions_ & (1u << 9)) || DispatchPointer(vm, input, error);
    case WinAndInputKindV1::TouchDown:
    case WinAndInputKindV1::TouchMove:
    case WinAndInputKindV1::TouchUp:
    case WinAndInputKindV1::TouchCancel:
    case WinAndInputKindV1::PointerButton:
    case WinAndInputKindV1::PointerLeave:
        return DispatchPointer(vm, input, error);
    case WinAndInputKindV1::Wheel:
        return DispatchWheel(vm, input, error);
    case WinAndInputKindV1::Key:
    case WinAndInputKindV1::Text:
        return DispatchKey(vm, input, error);
    }
    error = L"Win32 input used an unknown Android input kind.";
    return false;
}

bool ArtInputDispatcher::DispatchPointer(JavaVmSession& vm, const WinAndInputV1& input,
                                          std::wstring& error) {
    auto* env = vm.env();
    LocalFrame locals(env);
    if (!locals) {
        error = L"ART could not allocate JNI references for pointer input.";
        return false;
    }
    const auto now = UptimeMillis();
    using Kind = WinAndInputKindV1;
    using Change = TouchState::Change;
    TouchFrame touch;
    const bool is_touch = input.kind >= Kind::TouchDown && input.kind <= Kind::TouchCancel;
    if (is_touch) {
        const auto change = input.kind == Kind::TouchDown ? Change::Down :
            input.kind == Kind::TouchUp ? Change::Up :
            input.kind == Kind::TouchMove ? Change::Move : Change::Cancel;
        touch = touch_state_.Update(change, input.value, input.x, input.y, now);
        if (!touch.count) return true;
    }
    const int count = is_touch ? touch.count : 1;
    const auto pointer_event = is_touch ? MousePointerEvent{touch.action, false, 0, touch.down_time}
        : input.kind == WinAndInputKindV1::PointerButton
        ? pointer_state_.Button(input.value, now)
        : input.kind == WinAndInputKindV1::PointerLeave
            ? pointer_state_.Leave(now)
            : pointer_state_.Move(now);
    if (!pointer_event.dispatch) return true;

    const auto* table = *static_cast<void***>(env);
    using NewObjectArray = void* (BIONIC_CALL *)(void*, int, void*, void*);
    using SetObjectArray = void (BIONIC_CALL *)(void*, void*, int, void*);
    using GetField = void* (BIONIC_CALL *)(void*, void*, const char*, const char*);
    using SetIntField = void (BIONIC_CALL *)(void*, void*, void*, int);
    using SetFloatField = void (BIONIC_CALL *)(void*, void*, void*, float);

    auto* motion_class = FindClass(env, "android/view/MotionEvent");
    auto* properties_class = FindClass(env, "android/view/MotionEvent$PointerProperties");
    auto* coords_class = FindClass(env, "android/view/MotionEvent$PointerCoords");
    auto* properties_constructor = properties_class
        ? GetMethod(env, properties_class, "<init>", "()V") : nullptr;
    auto* coords_constructor = coords_class
        ? GetMethod(env, coords_class, "<init>", "()V") : nullptr;
    auto* obtain = motion_class ? GetStaticMethod(env, motion_class, "obtain",
        "(JJII[Landroid/view/MotionEvent$PointerProperties;[Landroid/view/MotionEvent$PointerCoords;IIFFIIIII)Landroid/view/MotionEvent;")
        : nullptr;
    if (!FinishCall(env, error, L"Android pointer event methods could not be resolved.") ||
        !motion_class || !properties_constructor || !coords_constructor || !obtain) {
        if (error.empty()) error = L"Android pointer event methods are unavailable.";
        return false;
    }

    const auto get_field = winand::guest::MakeGuestJniFunction<GetField>(table, 94);
    auto* id_field = get_field(env, properties_class, "id", "I");
    auto* tool_type_field = get_field(env, properties_class, "toolType", "I");
    auto* x_field = get_field(env, coords_class, "x", "F");
    auto* y_field = get_field(env, coords_class, "y", "F");
    auto* pressure_field = get_field(env, coords_class, "pressure", "F");
    auto* size_field = get_field(env, coords_class, "size", "F");
    if (!FinishCall(env, error, L"Android pointer field lookup failed.") ||
        !id_field || !tool_type_field || !x_field || !y_field || !pressure_field || !size_field)
        return false;
    auto* properties_array = winand::guest::MakeGuestJniFunction<NewObjectArray>(table, 172)(
        env, count, properties_class, nullptr);
    if (!FinishCall(env, error, L"Pointer properties allocation failed.") || !properties_array) return false;
    auto* coords_array = winand::guest::MakeGuestJniFunction<NewObjectArray>(table, 172)(
        env, count, coords_class, nullptr);
    if (!FinishCall(env, error, L"Pointer coordinates allocation failed.") || !coords_array) return false;
    const auto set_int = winand::guest::MakeGuestJniFunction<SetIntField>(table, 109);
    const auto set_float = winand::guest::MakeGuestJniFunction<SetFloatField>(table, 111);
    const auto set_element = winand::guest::MakeGuestJniFunction<SetObjectArray>(table, 174);
    for (int i = 0; i < count; ++i) {
        auto* properties = NewObject(env, properties_class, properties_constructor, nullptr);
        if (!FinishCall(env, error, L"Pointer properties creation failed.") || !properties) return false;
        auto* coords = NewObject(env, coords_class, coords_constructor, nullptr);
        if (!FinishCall(env, error, L"Pointer coordinates creation failed.") || !coords) return false;
        const auto& contact = touch.contacts[i];
        set_int(env, properties, id_field, is_touch ? contact.id : 0);
        set_int(env, properties, tool_type_field, AndroidPointerToolType(pointer_event));
        set_float(env, coords, x_field, static_cast<float>(is_touch ? contact.x : input.x));
        set_float(env, coords, y_field, static_cast<float>(is_touch ? contact.y : input.y));
        const int action = pointer_event.action & 0xff;
        const bool lifted = action == 1 || action == 3 ||
            (action == 6 && (pointer_event.action >> 8) == i);
        set_float(env, coords, pressure_field, pointer_event.generic || lifted ? 0.0f : 1.0f);
        set_float(env, coords, size_field, pointer_event.generic ? 0.0f : 1.0f);
        set_element(env, properties_array, i, properties);
        set_element(env, coords_array, i, coords);
        if (!FinishCall(env, error, L"Android pointer initialization failed.")) return false;
    }
    JValue event_arguments[15]{};
    event_arguments[0].value.j = static_cast<long long>(pointer_event.down_time);
    event_arguments[1].value.j = static_cast<long long>(now);
    event_arguments[2].value.i = pointer_event.action;
    event_arguments[3].value.i = count;
    event_arguments[4].value.l = properties_array;
    event_arguments[5].value.l = coords_array;
    event_arguments[6].value.i = AndroidMetaState(input.modifiers);
    event_arguments[7].value.i = is_touch ? 0 : pointer_event.button_state;
    event_arguments[8].value.f = 1.0f;
    event_arguments[9].value.f = 1.0f;
    event_arguments[10].value.i = -1; // Virtual mouse device.
    event_arguments[12].value.i = AndroidPointerSource(pointer_event);
    auto* event = CallStaticObject(env, motion_class, obtain, event_arguments);
    if (event && pointer_event.action_button) {
        auto* set_button = GetMethod(env, motion_class, "setActionButton", "(I)V");
        JValue button[1]{};
        button[0].value.i = pointer_event.action_button;
        if (set_button) CallVoid(env, event, set_button, button);
    }
    if (!FinishCall(env, error, L"Android could not construct a mouse MotionEvent.") || !event) {
        Recycle(env, event, motion_class);
        if (error.empty()) error = L"Android could not construct a mouse MotionEvent.";
        return false;
    }
    void* decor = nullptr;
    auto* root = CurrentViewRoot(env, vm.launcher_activity(), decor, error);
    if (!root) {
        Recycle(env, event, motion_class);
        return false;
    }
    const bool has_root_input = HasViewRootInputPipeline(env, root, error);
    if (!error.empty()) {
        Recycle(env, event, motion_class);
        return false;
    }
    bool handled = false;
    const bool dispatched = has_root_input
        ? QueueInputEvent(vm, root, event, last_used_view_root_raw_dispatch_, error)
        : DispatchToDecor(env, decor, event,
            pointer_event.generic ? "dispatchGenericMotionEvent" : "dispatchTouchEvent",
            "(Landroid/view/MotionEvent;)Z", error, &handled);
    if (!dispatched) {
        Recycle(env, event, motion_class);
        return false;
    }
    // ViewRootImpl owns queued events; direct DecorView dispatch leaves ownership here.
    if (!has_root_input) Recycle(env, event, motion_class);
    last_event_dispatched_ = true;

    if (pointer_event.generic && (pointer_event.action == 9 || pointer_event.action == 7 ||
                                  pointer_event.action == 10)) {
        hover_actions_ |= 1u << pointer_event.action;
        if (handled) handled_hover_actions_ |= 1u << pointer_event.action;
    }
    if (!pointer_event.generic && pointer_event.action == 1) {
        const auto module = ::GetModuleHandleW(L"libbionic-win.dll");
        using TakeActivityLaunch = int (BIONIC_CALL *)(wchar_t*, uint32_t,
                                                       wchar_t*, uint32_t);
        const auto take_launch = module ? reinterpret_cast<TakeActivityLaunch>(
            ::GetProcAddress(module, "WinAndTakePendingActivityLaunchV1")) : nullptr;
        if (take_launch) {
            std::array<wchar_t, 1025> package{};
            std::array<wchar_t, 4097> class_name{};
            const int launch = take_launch(package.data(), static_cast<uint32_t>(package.size()),
                                           class_name.data(), static_cast<uint32_t>(class_name.size()));
            std::fwprintf(stderr, L"[WinAnd ART] Pending Activity launch status=%d.\n", launch);
            if (launch < 0) {
                error = L"The Android Activity launch request exceeded the supported component-name size.";
                return false;
            }
            if (launch > 0 && !vm.StartActivity(package.data(), class_name.data(), error)) {
                std::fwprintf(stderr, L"[WinAnd ART] Activity launch failed: %ls\n", error.c_str());
                return false;
            }
        }
    }
    return true;
}

bool ArtInputDispatcher::DispatchWheel(JavaVmSession& vm, const WinAndInputV1& input,
                                        std::wstring& error) {
    auto* env = vm.env();
    LocalFrame locals(env);
    if (!locals) {
        error = L"ART could not allocate JNI references for wheel input.";
        return false;
    }
    const auto* table = *static_cast<void***>(env);
    using NewObjectArray = void* (BIONIC_CALL *)(void*, int, void*, void*);
    using SetObjectArray = void (BIONIC_CALL *)(void*, void*, int, void*);
    using GetField = void* (BIONIC_CALL *)(void*, void*, const char*, const char*);
    using SetIntField = void (BIONIC_CALL *)(void*, void*, void*, int);
    using SetFloatField = void (BIONIC_CALL *)(void*, void*, void*, float);

    auto* motion_class = FindClass(env, "android/view/MotionEvent");
    auto* properties_class = FindClass(env, "android/view/MotionEvent$PointerProperties");
    auto* coords_class = FindClass(env, "android/view/MotionEvent$PointerCoords");
    auto* properties_constructor = properties_class
        ? GetMethod(env, properties_class, "<init>", "()V") : nullptr;
    auto* coords_constructor = coords_class
        ? GetMethod(env, coords_class, "<init>", "()V") : nullptr;
    auto* set_axis = coords_class
        ? GetMethod(env, coords_class, "setAxisValue", "(IF)V") : nullptr;
    auto* obtain = motion_class ? GetStaticMethod(env, motion_class, "obtain",
        "(JJII[Landroid/view/MotionEvent$PointerProperties;[Landroid/view/MotionEvent$PointerCoords;IIFFIIIII)Landroid/view/MotionEvent;")
        : nullptr;
    auto* recycle = motion_class ? GetMethod(env, motion_class, "recycle", "()V") : nullptr;
    if (!FinishCall(env, error, L"Android wheel event methods could not be resolved.") ||
        !motion_class || !properties_constructor || !coords_constructor ||
        !set_axis || !obtain || !recycle) {
        if (error.empty()) error = L"Android wheel event methods are unavailable.";
        return false;
    }

    auto* properties = NewObject(env, properties_class, properties_constructor, nullptr);
    auto* coords = NewObject(env, coords_class, coords_constructor, nullptr);
    const auto get_field = winand::guest::MakeGuestJniFunction<GetField>(table, 94);
    auto* id_field = get_field(env, properties_class, "id", "I");
    auto* tool_type_field = get_field(env, properties_class, "toolType", "I");
    auto* x_field = get_field(env, coords_class, "x", "F");
    auto* y_field = get_field(env, coords_class, "y", "F");
    if (properties && id_field)
        winand::guest::MakeGuestJniFunction<SetIntField>(table, 109)(env, properties, id_field, 0);
    if (properties && tool_type_field)
        winand::guest::MakeGuestJniFunction<SetIntField>(table, 109)(env, properties, tool_type_field, 3);
    if (coords && x_field)
        winand::guest::MakeGuestJniFunction<SetFloatField>(table, 111)(env, coords, x_field,
            static_cast<float>(input.x));
    if (coords && y_field)
        winand::guest::MakeGuestJniFunction<SetFloatField>(table, 111)(env, coords, y_field,
            static_cast<float>(input.y));
    const bool horizontal = (input.modifiers & 0x10000U) != 0;
    JValue axis_arguments[2]{};
    axis_arguments[0].value.i = AndroidWheelAxis(horizontal);
    axis_arguments[1].value.f = AndroidWheelDistance(input.value);
    if (coords) CallVoid(env, coords, set_axis, axis_arguments);
    auto* properties_array = winand::guest::MakeGuestJniFunction<NewObjectArray>(table, 172)(
        env, 1, properties_class, nullptr);
    auto* coords_array = winand::guest::MakeGuestJniFunction<NewObjectArray>(table, 172)(
        env, 1, coords_class, nullptr);
    if (properties_array)
        winand::guest::MakeGuestJniFunction<SetObjectArray>(table, 174)(env, properties_array, 0, properties);
    if (coords_array)
        winand::guest::MakeGuestJniFunction<SetObjectArray>(table, 174)(env, coords_array, 0, coords);
    if (HasException(env) || !properties || !coords || !id_field || !tool_type_field ||
        !x_field || !y_field || !properties_array || !coords_array) {
        if (HasException(env)) ClearException(env);
        error = L"Android could not construct mouse wheel coordinates.";
        return false;
    }

    const auto now = UptimeMillis();
    JValue arguments[15]{};
    arguments[0].value.j = static_cast<long long>(now);
    arguments[1].value.j = static_cast<long long>(now);
    arguments[2].value.i = 8; // MotionEvent.ACTION_SCROLL
    arguments[3].value.i = 1;
    arguments[4].value.l = properties_array;
    arguments[5].value.l = coords_array;
    arguments[6].value.i = AndroidMetaState(input.modifiers);
    arguments[7].value.i = pointer_state_.buttons();
    arguments[8].value.f = 1.0f;
    arguments[9].value.f = 1.0f;
    arguments[10].value.i = -1; // Virtual mouse device.
    arguments[12].value.i = 0x00002002; // InputDevice.SOURCE_MOUSE
    auto* event = CallStaticObject(env, motion_class, obtain, arguments);
    if (HasException(env) || !event) {
        if (HasException(env)) ClearException(env);
        error = L"Android could not create a mouse wheel MotionEvent.";
        return false;
    }
    void* decor = nullptr;
    auto* root = CurrentViewRoot(env, vm.launcher_activity(), decor, error);
    if (!root) {
        CallVoid(env, event, recycle, nullptr);
        return false;
    }
    const bool has_root_input = HasViewRootInputPipeline(env, root, error);
    if (!error.empty()) {
        CallVoid(env, event, recycle, nullptr);
        return false;
    }
    const bool dispatched = has_root_input
        ? QueueInputEvent(vm, root, event, last_used_view_root_raw_dispatch_, error)
        : DispatchToDecor(env, decor, event, "dispatchGenericMotionEvent",
            "(Landroid/view/MotionEvent;)Z", error);
    if (!dispatched) {
        CallVoid(env, event, recycle, nullptr);
        return false;
    }
    if (!has_root_input) CallVoid(env, event, recycle, nullptr);
    last_event_dispatched_ = true;
    return true;
}

bool ArtInputDispatcher::DispatchKey(JavaVmSession& vm, const WinAndInputV1& input,
                                      std::wstring& error) {
    auto* env = vm.env();
    LocalFrame locals(env);
    if (!locals) {
        error = L"ART could not allocate JNI references for keyboard input.";
        return false;
    }
    if (input.kind == WinAndInputKindV1::Text)
        return DispatchText(vm, input, error);

    const auto meta_state = AndroidMetaState(input.modifiers);
    constexpr int meta_ctrl_alt = 0x00001002;
    if (IsTextProducingKey(input.value) && !(meta_state & meta_ctrl_alt) &&
        !(meta_state & 0x00010000))
        return true; // WM_CHAR commits the translated text through InputConnection.

    auto* key_class = FindClass(env, "android/view/KeyEvent");
    void* event = nullptr;
    auto* constructor = key_class ? GetMethod(env, key_class, "<init>",
        "(JJIIIIIIII)V") : nullptr;
    const int code = AndroidKeyCode(input.value);
    if (!code) return true;
    const auto now = UptimeMillis();
    const bool up = (input.modifiers & 0x80000000U) != 0;
    const auto repeat_field = static_cast<unsigned>(input.modifiers & 0xffffU);
    const bool repeated = (input.modifiers & 0x40000000U) != 0;
    const auto timing = key_down_times_.ForEvent(
        static_cast<std::uint32_t>(input.value), up, repeated, repeat_field, now);
    JValue arguments[10]{};
    arguments[0].value.j = static_cast<long long>(timing.down_time);
    arguments[1].value.j = static_cast<long long>(now);
    arguments[2].value.i = up ? 1 : 0; // KeyEvent.ACTION_UP / ACTION_DOWN
    arguments[3].value.i = code;
    arguments[4].value.i = timing.repeat_count;
    arguments[5].value.i = meta_state;
    arguments[6].value.i = -1; // KeyCharacterMap.VIRTUAL_KEYBOARD.
    arguments[7].value.i = static_cast<int>((input.modifiers >> 16) & 0xffU);
    arguments[8].value.i = 0;
    arguments[9].value.i = 0x00000101; // InputDevice.SOURCE_KEYBOARD.
    event = constructor ? NewObject(env, key_class, constructor, arguments) : nullptr;
    if (!FinishCall(env, error, L"Android could not construct a KeyEvent.") ||
        !key_class || !event) {
        if (error.empty()) error = L"Android key event methods are unavailable.";
        return false;
    }
    void* decor = nullptr;
    auto* root = CurrentViewRoot(env, vm.launcher_activity(), decor, error);
    if (!root) {
        auto* recycle = GetMethod(env, key_class, "recycle", "()V");
        if (recycle) CallVoid(env, event, recycle, nullptr);
        return false;
    }
    const bool has_root_input = HasViewRootInputPipeline(env, root, error);
    if (!error.empty()) {
        auto* recycle = GetMethod(env, key_class, "recycle", "()V");
        if (recycle) CallVoid(env, event, recycle, nullptr);
        return false;
    }
    const bool dispatched = has_root_input
        ? QueueInputEvent(vm, root, event, last_used_view_root_raw_dispatch_, error)
        : DispatchToDecor(env, decor, event, "dispatchKeyEvent",
            "(Landroid/view/KeyEvent;)Z", error);
    if (!dispatched) {
        auto* recycle = GetMethod(env, key_class, "recycle", "()V");
        if (recycle) CallVoid(env, event, recycle, nullptr);
        return false;
    }
    if (!has_root_input) {
        auto* recycle = GetMethod(env, key_class, "recycle", "()V");
        if (recycle) CallVoid(env, event, recycle, nullptr);
    }
    last_event_dispatched_ = true;
    return true;
}

bool ArtInputDispatcher::DispatchText(JavaVmSession& vm, const WinAndInputV1& input,
                                     std::wstring& error) {
    if (input.value < 0x20) return true;
    const auto text_chunk = text_decoder_.Push(static_cast<std::uint16_t>(input.value));
    if (text_chunk.size == 0) return true;
    auto* env = vm.env();
    const auto* table = *static_cast<void***>(env);
    using NewString = void* (BIONIC_CALL *)(void*, const std::uint16_t*, int);

    auto* activity_class = FindClass(env, "android/app/Activity");
    auto* get_current_focus = activity_class
        ? GetMethod(env, activity_class, "getCurrentFocus", "()Landroid/view/View;") : nullptr;
    auto* focused_view = get_current_focus
        ? CallObject(env, vm.launcher_activity(), get_current_focus, nullptr) : nullptr;
    if (!FinishCall(env, error, L"Android could not find the focused text editor.")) return false;
    if (focused_view) {
        auto* view_class = FindClass(env, "android/view/View");
        auto* editor_info_class = FindClass(env, "android/view/inputmethod/EditorInfo");
        auto* editor_info_constructor = editor_info_class
            ? GetMethod(env, editor_info_class, "<init>", "()V") : nullptr;
        auto* create_connection = view_class
            ? GetMethod(env, view_class, "onCreateInputConnection",
                "(Landroid/view/inputmethod/EditorInfo;)Landroid/view/inputmethod/InputConnection;")
            : nullptr;
        auto* editor_info = editor_info_constructor
            ? NewObject(env, editor_info_class, editor_info_constructor, nullptr) : nullptr;
        JValue connection_arguments[1]{};
        connection_arguments[0].value.l = editor_info;
        auto* input_connection = create_connection && editor_info
            ? CallObject(env, focused_view, create_connection, connection_arguments) : nullptr;
        if (!FinishCall(env, error, L"Android could not create a text input connection.")) return false;
        if (input_connection) {
            auto* input_connection_class = FindClass(env, "android/view/inputmethod/InputConnection");
            auto* commit_text = input_connection_class
                ? GetMethod(env, input_connection_class, "commitText",
                    "(Ljava/lang/CharSequence;I)Z") : nullptr;
            auto* text = winand::guest::MakeGuestJniFunction<NewString>(table, 163)(
                env, text_chunk.units.data(), static_cast<int>(text_chunk.size));
            if (!FinishCall(env, error, L"Android could not prepare committed text.") ||
                !commit_text || !text) {
                if (error.empty()) error = L"Android's text input connection is unavailable.";
                return false;
            }
            JValue commit_arguments[2]{};
            commit_arguments[0].value.l = text;
            commit_arguments[1].value.i = 1;
            last_event_dispatched_ = CallBoolean(env, input_connection, commit_text, commit_arguments);
            return FinishCall(env, error, L"Android rejected committed keyboard text.");
        }
    }

    // Preserve basic typing when no editable View exposes an InputConnection.
    auto* key_class = FindClass(env, "android/view/KeyEvent");
    auto* constructor = key_class
        ? GetMethod(env, key_class, "<init>", "(JLjava/lang/String;II)V") : nullptr;
    auto* text = winand::guest::MakeGuestJniFunction<NewString>(table, 163)(
        env, text_chunk.units.data(), static_cast<int>(text_chunk.size));
    const auto now = UptimeMillis();
    JValue arguments[4]{};
    arguments[0].value.j = static_cast<long long>(now);
    arguments[1].value.l = text;
    arguments[2].value.i = -1;
    void* event = constructor ? NewObject(env, key_class, constructor, arguments) : nullptr;
    if (!FinishCall(env, error, L"Android could not construct a text KeyEvent.") ||
        !activity_class || !event) {
        if (error.empty()) error = L"Android text dispatch methods are unavailable.";
        return false;
    }
    void* decor = nullptr;
    auto* root = CurrentViewRoot(env, vm.launcher_activity(), decor, error);
    if (!root) {
        auto* recycle = GetMethod(env, key_class, "recycle", "()V");
        if (recycle) CallVoid(env, event, recycle, nullptr);
        return false;
    }
    const bool has_root_input = HasViewRootInputPipeline(env, root, error);
    if (!error.empty()) {
        auto* recycle = GetMethod(env, key_class, "recycle", "()V");
        if (recycle) CallVoid(env, event, recycle, nullptr);
        return false;
    }
    const bool dispatched = has_root_input
        ? QueueInputEvent(vm, root, event, last_used_view_root_raw_dispatch_, error)
        : DispatchToDecor(env, decor, event, "dispatchKeyEvent",
            "(Landroid/view/KeyEvent;)Z", error);
    if (!dispatched) {
        auto* recycle = GetMethod(env, key_class, "recycle", "()V");
        if (recycle) CallVoid(env, event, recycle, nullptr);
        return false;
    }
    if (!has_root_input) {
        auto* recycle = GetMethod(env, key_class, "recycle", "()V");
        if (recycle) CallVoid(env, event, recycle, nullptr);
    }
    last_event_dispatched_ = true;
    return true;
}

} // namespace winand::runtime
