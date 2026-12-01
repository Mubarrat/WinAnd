#pragma once

#include "session_ids.h"
#include "value.h"

namespace winand::devtools {

// Remap only schema-defined DAP reference fields. Arbitrary numbers inside
// values, memory references, launch arguments, etc. are never interpreted as ids.
inline void RemapNativeRequest(Value::Object& message, const SessionIds& ids) {
    const auto it = message.find(L"arguments");
    if (it == message.end()) return;
    auto* args = std::get_if<Value::Object>(&it->second.data);
    if (!args) return;
    const auto rewrite = [&](const wchar_t* field, IdKind kind) {
        const auto it = args->find(field);
        if (it == args->end()) return;
        const auto* value = std::get_if<double>(&it->second.data);
        if (!value) throw std::runtime_error("Invalid DAP reference field");
        it->second = Value{ids.Raw(kind,*value)};
    };
    rewrite(L"threadId",IdKind::Thread);
    rewrite(L"frameId",IdKind::Frame);
    rewrite(L"variablesReference",IdKind::Variable);
}

inline void RemapNativeMessage(Value::Object& message, SessionIds& ids) {
    const auto body_it = message.find(L"body");
    if (body_it == message.end()) return;
    auto* body = std::get_if<Value::Object>(&body_it->second.data);
    if (!body) return;
    const auto remap = [&](Value::Object& object, const wchar_t* field, IdKind kind) {
        const auto it = object.find(field);
        if (it != object.end()) if (auto* n = std::get_if<double>(&it->second.data)) *n = ids.Native(kind,*n);
    };
    const auto collection = [&](const wchar_t* field, const wchar_t* member, IdKind kind) {
        const auto it = body->find(field);
        if (it == body->end()) return;
        if (auto* items = std::get_if<Value::Array>(&it->second.data))
            for (auto& item : *items) if (auto* fields = std::get_if<Value::Object>(&item.data)) remap(*fields,member,kind);
    };
    const Value view{message};
    if (view.string({L"type"}) == L"response") {
        const auto command = view.string({L"command"}).value_or(L"");
        if (command == L"threads") collection(L"threads",L"id",IdKind::Thread);
        else if (command == L"stackTrace") collection(L"stackFrames",L"id",IdKind::Frame);
        else if (command == L"scopes") collection(L"scopes",L"variablesReference",IdKind::Variable);
        else if (command == L"variables") collection(L"variables",L"variablesReference",IdKind::Variable);
        else if (command == L"evaluate" || command == L"setVariable" || command == L"setExpression") remap(*body,L"variablesReference",IdKind::Variable);
        else if (command == L"setBreakpoints" || command == L"setFunctionBreakpoints" || command == L"setInstructionBreakpoints" || command == L"setDataBreakpoints" || command == L"setExceptionBreakpoints") collection(L"breakpoints",L"id",IdKind::Breakpoint);
    } else if (view.string({L"type"}) == L"event") {
        remap(*body,L"threadId",IdKind::Thread);
        remap(*body,L"stackFrameId",IdKind::Frame);
        if (const auto it = body->find(L"breakpoint"); it != body->end())
            if (auto* object = std::get_if<Value::Object>(&it->second.data)) remap(*object,L"id",IdKind::Breakpoint);
        if (const auto it = body->find(L"hitBreakpointIds"); it != body->end())
            if (auto* values = std::get_if<Value::Array>(&it->second.data))
                for (auto& item : *values) if (auto* n = std::get_if<double>(&item.data)) *n = ids.Native(IdKind::Breakpoint,*n);
    }
}

} // namespace winand::devtools
