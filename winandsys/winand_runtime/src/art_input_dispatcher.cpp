#include <windows.h>

#include "art_input_dispatcher.h"
#include "art_vm_startup.h"

#include <algorithm>
#include <cstdint>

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
        active_ = reinterpret_cast<Push>(table[19])(env_, 32) == 0;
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

void* GetStaticMethod(void* env, void* type, const char* name, const char* signature) {
    const auto* table = *static_cast<void***>(env);
    using Get = void* (BIONIC_CALL *)(void*, void*, const char*, const char*);
    return reinterpret_cast<Get>(table[113])(env, type, name, signature);
}

void* NewObject(void* env, void* type, void* constructor, const JValue* arguments) {
    const auto* table = *static_cast<void***>(env);
    using New = void* (BIONIC_CALL *)(void*, void*, void*, const JValue*);
    return reinterpret_cast<New>(table[30])(env, type, constructor, arguments);
}

void CallVoid(void* env, void* instance, void* method, const JValue* arguments) {
    const auto* table = *static_cast<void***>(env);
    using Call = void (BIONIC_CALL *)(void*, void*, void*, const JValue*);
    reinterpret_cast<Call>(table[63])(env, instance, method, arguments);
}

void* CallStaticObject(void* env, void* type, void* method, const JValue* arguments) {
    const auto* table = *static_cast<void***>(env);
    using Call = void* (BIONIC_CALL *)(void*, void*, void*, const JValue*);
    return reinterpret_cast<Call>(table[116])(env, type, method, arguments);
}

bool CallBoolean(void* env, void* instance, void* method, const JValue* arguments) {
    const auto* table = *static_cast<void***>(env);
    using Call = unsigned char (BIONIC_CALL *)(void*, void*, void*, const JValue*);
    return reinterpret_cast<Call>(table[39])(env, instance, method, arguments) != 0;
}

int AndroidKeyCode(int virtual_key) {
    if (virtual_key >= 'A' && virtual_key <= 'Z') return 29 + virtual_key - 'A';
    if (virtual_key >= '0' && virtual_key <= '9') return 7 + virtual_key - '0';
    switch (virtual_key) {
    case VK_BACK: return 67;
    case VK_TAB: return 61;
    case VK_RETURN: return 66;
    case VK_ESCAPE: return 111;
    case VK_SPACE: return 62;
    case VK_PRIOR: return 92;
    case VK_NEXT: return 93;
    case VK_END: return 123;
    case VK_HOME: return 122;
    case VK_LEFT: return 21;
    case VK_UP: return 19;
    case VK_RIGHT: return 22;
    case VK_DOWN: return 20;
    case VK_INSERT: return 124;
    case VK_DELETE: return 112;
    case VK_SHIFT: return 59;
    case VK_CONTROL: return 113;
    case VK_MENU: return 57;
    case VK_LWIN: return 117;
    case VK_RWIN: return 118;
    case VK_F1: return 131;
    case VK_F2: return 132;
    case VK_F3: return 133;
    case VK_F4: return 134;
    case VK_F5: return 135;
    case VK_F6: return 136;
    case VK_F7: return 137;
    case VK_F8: return 138;
    case VK_F9: return 139;
    case VK_F10: return 140;
    case VK_F11: return 141;
    case VK_F12: return 142;
    default: return 0;
    }
}

int MetaState() {
    int state = 0;
    if (::GetKeyState(VK_SHIFT) < 0) state |= 0x00000001;
    if (::GetKeyState(VK_MENU) < 0) state |= 0x00000002;
    if (::GetKeyState(VK_CONTROL) < 0) state |= 0x00001000;
    if (::GetKeyState(VK_LWIN) < 0 || ::GetKeyState(VK_RWIN) < 0) state |= 0x00010000;
    return state;
}

bool FinishCall(void* env, std::wstring& error, const wchar_t* message) {
    if (!HasException(env)) return true;
    ClearException(env);
    error = message;
    return false;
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
    switch (input.kind) {
    case WinAndInputKindV1::PointerMove:
    case WinAndInputKindV1::PointerButton:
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
    auto* activity_class = FindClass(env, "android/app/Activity");
    auto* motion_class = FindClass(env, "android/view/MotionEvent");
    auto* obtain = motion_class ? GetStaticMethod(env, motion_class, "obtain",
        "(JJIFFI)Landroid/view/MotionEvent;") : nullptr;
    auto* dispatch_touch = activity_class ? GetMethod(env, activity_class, "dispatchTouchEvent",
        "(Landroid/view/MotionEvent;)Z") : nullptr;
    auto* dispatch_generic = activity_class ? GetMethod(env, activity_class,
        "dispatchGenericMotionEvent", "(Landroid/view/MotionEvent;)Z") : nullptr;
    auto* set_source = motion_class ? GetMethod(env, motion_class, "setSource", "(I)V") : nullptr;
    auto* set_button_state = motion_class
        ? GetMethod(env, motion_class, "setButtonState", "(I)V") : nullptr;
    if (!FinishCall(env, error, L"Android pointer event methods could not be resolved.") ||
        !activity_class || !motion_class || !obtain || !dispatch_touch || !dispatch_generic ||
        !set_source || !set_button_state) {
        if (error.empty()) error = L"Android pointer event methods are unavailable.";
        return false;
    }

    constexpr int action_down = 0;
    constexpr int action_up = 1;
    constexpr int action_move = 2;
    constexpr int action_hover_move = 7;
    constexpr int source_mouse = 0x00002002;
    constexpr int button_primary = 1;
    int action = action_hover_move;
    bool generic = true;
    int button_state = 0;
    auto now = ::GetTickCount64();
    if (input.kind == WinAndInputKindV1::PointerButton) {
        if (input.value == 1) {
            pointer_down_time_ = now;
            pointer_down_ = true;
            action = action_down;
            generic = false;
            button_state = button_primary;
        } else if (input.value == -1 && pointer_down_) {
            action = action_up;
            generic = false;
            now = std::max(now, pointer_down_time_);
        } else {
            return true;
        }
    } else if (pointer_down_) {
        action = action_move;
        generic = false;
        button_state = button_primary;
    }
    const auto down_time = pointer_down_ ? pointer_down_time_ : now;
    JValue event_arguments[6]{};
    event_arguments[0].value.j = static_cast<long long>(down_time);
    event_arguments[1].value.j = static_cast<long long>(now);
    event_arguments[2].value.i = action;
    event_arguments[3].value.f = static_cast<float>(input.x);
    event_arguments[4].value.f = static_cast<float>(input.y);
    event_arguments[5].value.i = MetaState();
    auto* event = CallStaticObject(env, motion_class, obtain, event_arguments);
    JValue source_argument[1]{};
    source_argument[0].value.i = source_mouse;
    if (event) CallVoid(env, event, set_source, source_argument);
    JValue button_argument[1]{};
    button_argument[0].value.i = button_state;
    if (event) CallVoid(env, event, set_button_state, button_argument);
    if (!FinishCall(env, error, L"Android could not construct a mouse MotionEvent.") || !event) {
        Recycle(env, event, motion_class);
        if (error.empty()) error = L"Android could not construct a mouse MotionEvent.";
        return false;
    }
    JValue dispatch_argument[1]{};
    dispatch_argument[0].value.l = event;
    CallBoolean(env, vm.launcher_activity(), generic ? dispatch_generic : dispatch_touch,
        dispatch_argument);
    Recycle(env, event, motion_class);
    if (input.kind == WinAndInputKindV1::PointerButton && input.value == -1)
        pointer_down_ = false;
    return FinishCall(env, error, L"The launcher Activity rejected a mouse event.");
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

    auto* activity_class = FindClass(env, "android/app/Activity");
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
    auto* dispatch = activity_class
        ? GetMethod(env, activity_class, "dispatchGenericMotionEvent",
            "(Landroid/view/MotionEvent;)Z") : nullptr;
    auto* recycle = motion_class ? GetMethod(env, motion_class, "recycle", "()V") : nullptr;
    if (!FinishCall(env, error, L"Android wheel event methods could not be resolved.") ||
        !activity_class || !motion_class || !properties_constructor || !coords_constructor ||
        !set_axis || !obtain || !dispatch || !recycle) {
        if (error.empty()) error = L"Android wheel event methods are unavailable.";
        return false;
    }

    auto* properties = NewObject(env, properties_class, properties_constructor, nullptr);
    auto* coords = NewObject(env, coords_class, coords_constructor, nullptr);
    const auto get_field = reinterpret_cast<GetField>(table[94]);
    auto* id_field = get_field(env, properties_class, "id", "I");
    auto* tool_type_field = get_field(env, properties_class, "toolType", "I");
    auto* x_field = get_field(env, coords_class, "x", "F");
    auto* y_field = get_field(env, coords_class, "y", "F");
    if (properties && id_field)
        reinterpret_cast<SetIntField>(table[109])(env, properties, id_field, 0);
    if (properties && tool_type_field)
        reinterpret_cast<SetIntField>(table[109])(env, properties, tool_type_field, 3);
    if (coords && x_field)
        reinterpret_cast<SetFloatField>(table[111])(env, coords, x_field,
            static_cast<float>(input.x));
    if (coords && y_field)
        reinterpret_cast<SetFloatField>(table[111])(env, coords, y_field,
            static_cast<float>(input.y));
    const bool horizontal = (input.modifiers & 0x10000U) != 0;
    JValue axis_arguments[2]{};
    axis_arguments[0].value.i = horizontal ? 10 : 9;
    axis_arguments[1].value.f = static_cast<float>(input.value) / 120.0f;
    if (coords) CallVoid(env, coords, set_axis, axis_arguments);
    auto* properties_array = reinterpret_cast<NewObjectArray>(table[172])(
        env, 1, properties_class, nullptr);
    auto* coords_array = reinterpret_cast<NewObjectArray>(table[172])(
        env, 1, coords_class, nullptr);
    if (properties_array)
        reinterpret_cast<SetObjectArray>(table[174])(env, properties_array, 0, properties);
    if (coords_array)
        reinterpret_cast<SetObjectArray>(table[174])(env, coords_array, 0, coords);
    if (HasException(env) || !properties || !coords || !id_field || !tool_type_field ||
        !x_field || !y_field || !properties_array || !coords_array) {
        if (HasException(env)) ClearException(env);
        error = L"Android could not construct mouse wheel coordinates.";
        return false;
    }

    const auto now = ::GetTickCount64();
    JValue arguments[15]{};
    arguments[0].value.j = static_cast<long long>(now);
    arguments[1].value.j = static_cast<long long>(now);
    arguments[2].value.i = 8; // MotionEvent.ACTION_SCROLL
    arguments[3].value.i = 1;
    arguments[4].value.l = properties_array;
    arguments[5].value.l = coords_array;
    arguments[6].value.i = MetaState();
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
    JValue dispatch_argument[1]{};
    dispatch_argument[0].value.l = event;
    CallBoolean(env, vm.launcher_activity(), dispatch, dispatch_argument);
    CallVoid(env, event, recycle, nullptr);
    return FinishCall(env, error, L"The launcher Activity rejected a mouse wheel event.");
}

bool ArtInputDispatcher::DispatchKey(JavaVmSession& vm, const WinAndInputV1& input,
                                      std::wstring& error) {
    auto* env = vm.env();
    LocalFrame locals(env);
    if (!locals) {
        error = L"ART could not allocate JNI references for keyboard input.";
        return false;
    }
    auto* activity_class = FindClass(env, "android/app/Activity");
    auto* key_class = FindClass(env, "android/view/KeyEvent");
    auto* dispatch = activity_class ? GetMethod(env, activity_class, "dispatchKeyEvent",
        "(Landroid/view/KeyEvent;)Z") : nullptr;
    void* event = nullptr;
    if (input.kind == WinAndInputKindV1::Text) {
        const auto* table = *static_cast<void***>(env);
        using NewString = void* (BIONIC_CALL *)(void*, const std::uint16_t*, int);
        const auto character = static_cast<std::uint16_t>(input.value);
        auto* text = reinterpret_cast<NewString>(table[163])(env, &character, 1);
        auto* constructor = key_class ? GetMethod(env, key_class, "<init>",
            "(JLjava/lang/String;II)V") : nullptr;
        const auto now = ::GetTickCount64();
        JValue arguments[4]{};
        arguments[0].value.j = static_cast<long long>(now);
        arguments[1].value.l = text;
        arguments[2].value.i = -1;
        event = constructor ? NewObject(env, key_class, constructor, arguments) : nullptr;
    } else {
        auto* constructor = key_class ? GetMethod(env, key_class, "<init>", "(JJIII)V") : nullptr;
        const int code = AndroidKeyCode(input.value);
        if (!code) return true;
        const auto now = ::GetTickCount64();
        const bool up = (input.modifiers & 0x80000000U) != 0;
        const auto repeat_field = static_cast<unsigned>(input.modifiers & 0xffffU);
        JValue arguments[5]{};
        arguments[0].value.j = static_cast<long long>(now);
        arguments[1].value.j = static_cast<long long>(now);
        arguments[2].value.i = up ? 1 : 0; // KeyEvent.ACTION_UP / ACTION_DOWN
        arguments[3].value.i = code;
        arguments[4].value.i = up || repeat_field == 0 ? 0
            : static_cast<int>(repeat_field - 1);
        event = constructor ? NewObject(env, key_class, constructor, arguments) : nullptr;
    }
    if (!FinishCall(env, error, L"Android could not construct a KeyEvent.") ||
        !activity_class || !key_class || !dispatch || !event) {
        if (error.empty()) error = L"Android key event methods are unavailable.";
        return false;
    }
    JValue dispatch_argument[1]{};
    dispatch_argument[0].value.l = event;
    CallBoolean(env, vm.launcher_activity(), dispatch, dispatch_argument);
    auto* recycle = GetMethod(env, key_class, "recycle", "()V");
    if (recycle) CallVoid(env, event, recycle, nullptr);
    return FinishCall(env, error, L"The launcher Activity rejected a keyboard event.");
}

} // namespace winand::runtime
