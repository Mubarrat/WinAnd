#include "art_vm_startup.h"

#include <cstdlib>
#include <type_traits>

namespace {

int destroyed = 0;

void Require(bool condition) {
    if (!condition) std::abort();
}

int BIONIC_CALL Destroy(void* vm) {
    Require(vm == reinterpret_cast<void*>(1));
    ++destroyed;
    return 0;
}

} // namespace

int main() {
    static_assert(std::is_same_v<winand::runtime::JavaVmSession::DestroyFunction,
                                 int (BIONIC_CALL *)(void*)>);
    destroyed = 0;
    {
        winand::runtime::JavaVmSession session(reinterpret_cast<void*>(1),
                                               reinterpret_cast<void*>(2), Destroy);
        Require(session.vm() == reinterpret_cast<void*>(1));
        Require(session.env() == reinterpret_cast<void*>(2));
        Require(destroyed == 0);
        Require(session.Destroy() == 0);
        Require(destroyed == 1);
        Require(session.Destroy() == 0);
        Require(destroyed == 1);
    }
    Require(destroyed == 1);

    {
        winand::runtime::JavaVmSession session(reinterpret_cast<void*>(1),
                                               reinterpret_cast<void*>(2), Destroy);
    }
    Require(destroyed == 2);
}
