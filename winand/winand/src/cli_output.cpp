#include "cli_output.h"

#include "encoding.h"

#include <iostream>

namespace winand::cli {
namespace {

bool json_mode = false;
Value::Object result;

} // namespace

bool& JsonMode() {
    return json_mode;
}

void SetResult(Value::Object fields) {
    result = std::move(fields);
}

void EmitResult(int code, std::wstring error) {
    if (!JsonMode())
        return;
    result.insert_or_assign(L"ok", Value{code == 0});
    if (code != 0) {
        result.insert_or_assign(L"exit_code", Value{static_cast<double>(code)});
        result.insert_or_assign(L"error", Value{std::move(error)});
    }
    std::cout << encode_text(Value{std::move(result)}.serialize(0), Encoding::Utf8) << '\n';
}

} // namespace winand::cli
