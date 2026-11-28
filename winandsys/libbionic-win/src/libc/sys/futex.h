#pragma once

#include <stdint.h>

struct bionic_timespec;

int guest_futex(uint32_t* address, int operation, uint32_t value,
                const bionic_timespec* timeout, uint32_t bitset);
