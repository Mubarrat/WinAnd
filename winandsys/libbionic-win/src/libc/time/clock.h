#pragma once

#include <Windows.h>
#include "libc/time.h"

namespace bionic {

bool supported_clock(int clock);
bool valid_deadline(const bionic_timespec* deadline);
DWORD wait_milliseconds(int clock, const bionic_timespec* deadline);

} // namespace bionic
