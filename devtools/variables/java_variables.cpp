#include "jdwp_protocol.h"
#include "debug_values.h"
#include "encoding.h"

#include <bit>
#include <stdexcept>

namespace winand::devtools {
namespace {
namespace wire = jdwp;
wire::TaggedValue PrimitiveValue(unsigned tag, std::wstring_view value) {
    ScalarKind kind;
    unsigned bits;
    switch (tag) {
    case 'Z': kind = ScalarKind::Boolean; bits = 8; break;
    case 'B': kind = ScalarKind::Signed; bits = 8; break;
    case 'C': kind = ScalarKind::Unsigned; bits = 16; break;
    case 'S': kind = ScalarKind::Signed; bits = 16; break;
    case 'I': kind = ScalarKind::Signed; bits = 32; break;
    case 'J': kind = ScalarKind::Signed; bits = 64; break;
    case 'F': kind = ScalarKind::Float; bits = 32; break;
    case 'D': kind = ScalarKind::Float; bits = 64; break;
    default: throw std::runtime_error("Only primitive Java locals are editable.");
    }
    const auto raw = ParseScalarBits(value,kind,bits);
    if (!raw) throw std::runtime_error("Value does not fit the Java local type.");
    wire::TaggedValue result; result.tag = static_cast<wire::Byte>(tag);
    switch (tag) {
    case 'Z': result.value = *raw != 0; break;
    case 'B': result.value = std::bit_cast<int8_t>(static_cast<uint8_t>(*raw)); break;
    case 'C': result.value = static_cast<char16_t>(*raw); break;
    case 'S': result.value = std::bit_cast<int16_t>(static_cast<uint16_t>(*raw)); break;
    case 'I': result.value = std::bit_cast<int32_t>(static_cast<uint32_t>(*raw)); break;
    case 'J': result.value = std::bit_cast<int64_t>(*raw); break;
    case 'F': result.value = std::bit_cast<float>(static_cast<uint32_t>(*raw)); break;
    case 'D': result.value = std::bit_cast<double>(*raw); break;
    }
    return result;
}
}

Value::Object JdwpSession::SetLocal(uint64_t thread,uint64_t frame,uint64_t type,uint64_t method,uint64_t index,
                                    std::wstring_view name,std::wstring_view value) {
    if (index == UINT64_MAX) throw std::runtime_error("A native Java frame has no editable Java locals.");
    wire::Protocol protocol(*this);
    const auto table = protocol.Call<wire::Method::VariableTable>({{type},{method}});
    const auto target = winand::encode_text(name,Encoding::Utf8);
    const wire::VariableInfo* selected = nullptr;
    for (const auto& local : table.variables) {
        if (local.name != target || local.index < 0 || local.length <= 0 || local.signature.empty()) continue;
        const auto start = static_cast<uint64_t>(local.index);
        if (index < start || index-start >= static_cast<uint64_t>(local.length)) continue;
        if (selected && selected->slot != local.slot) throw std::runtime_error("Ambiguous Java local name.");
        selected = &local;
    }
    if (!selected) throw std::runtime_error("Java local is not in scope.");
    const auto tagged = PrimitiveValue(static_cast<unsigned char>(selected->signature.front()),value);
    protocol.Call<wire::StackFrame::SetValues>({{thread},{frame},{{selected->slot,tagged}}});
    for (auto& local : Locals(thread,frame,type,method,index)) if (local.string({L"name"}).value_or(L"") == name)
        return std::get<Value::Object>(std::move(local.data));
    throw std::runtime_error("Java local was changed but could not be read back.");
}

} // namespace winand::devtools
