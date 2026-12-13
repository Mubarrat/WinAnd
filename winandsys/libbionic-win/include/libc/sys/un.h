#pragma once
/* WinAnd: AF_UNIX sockaddr_un for guest sockets. */
#include <stddef.h>
#include <stdint.h>
struct bionic_sockaddr_un { uint16_t sun_family; char sun_path[108]; };
