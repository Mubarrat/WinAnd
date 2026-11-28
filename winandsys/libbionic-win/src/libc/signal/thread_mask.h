#pragma once

#include "libc/signal.h"

namespace bionic {
bionic_sigset_t thread_signal_mask() noexcept;
void inherit_signal_mask(bionic_sigset_t mask) noexcept;
}
