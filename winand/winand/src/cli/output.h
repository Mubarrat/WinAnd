#pragma once

#include "json.h"

namespace winand::cli {

bool &JsonMode();
void SetResult(Value::Object fields);
void EmitResult(int code, std::wstring error = {});

} // namespace winand::cli
