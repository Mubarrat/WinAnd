#include "jdwp_protocol.h"
using namespace winand::devtools::jdwp;
#define INSTANTIATE(C) template C::Reply winand::devtools::jdwp::Protocol::Call<C>(C::Request);
#include "typed_commands.inc"
#undef INSTANTIATE
