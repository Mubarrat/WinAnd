#pragma once

#include <stdint.h>



int guest_futex(uint32_t* address, int operation, uint32_t value,
                uintptr_t timeout_or_count, uint32_t* target, uint32_t value3);
