#pragma once
#include "../handles.h"
#include "../import.h"
#pragma comment(lib, "ws2_32.lib")

namespace cw32
{
	DECLARE_HANDLE_WRAPPER(Socket,
		DECLARE_METHOD(INT, Close, closesocket, 4, ())
		DECLARE_METHOD(INT, Shutdown, shutdown, 8, (INT how))
		DECLARE_METHOD(INT, Bind, bind, 12, (const void* address, INT addressLength))
		DECLARE_METHOD(INT, Connect, connect, 12, (const void* address, INT addressLength))
		DECLARE_METHOD(INT, Listen, listen, 8, (INT backlog))
		DECLARE_METHOD(Socket*, Accept, accept, 12, (void* address, INT* addressLength))
		DECLARE_METHOD(INT, Send, send, 16, (const CHAR* buffer, INT length, INT flags))
		DECLARE_METHOD(INT, Receive, recv, 16, (CHAR* buffer, INT length, INT flags))
		DECLARE_METHOD(INT, SendTo, sendto, 24, (const CHAR* buffer, INT length, INT flags, const void* destination, INT destinationLength))
		DECLARE_METHOD(INT, ReceiveFrom, recvfrom, 24, (CHAR* buffer, INT length, INT flags, void* source, INT* sourceLength))
		DECLARE_METHOD(INT, GetName, getsockname, 12, (void* address, INT* addressLength))
		DECLARE_METHOD(INT, GetPeerName, getpeername, 12, (void* address, INT* addressLength))
		DECLARE_METHOD(INT, GetOption, getsockopt, 20, (INT level, INT option, CHAR* value, INT* valueLength))
		DECLARE_METHOD(INT, SetOption, setsockopt, 20, (INT level, INT option, const CHAR* value, INT valueLength))
		DECLARE_STATIC_METHOD(INT, WSAStartup, WSAStartup, 8, (WORD version, void* data))
		DECLARE_STATIC_METHOD(INT, WSACleanup, WSACleanup, 0, ())
		DECLARE_STATIC_METHOD(Socket*, Create, socket, 12, (INT addressFamily, INT type, INT protocol))
		DECLARE_STATIC_METHOD(INT, select, select, 20, (INT ignored, void* readSet, void* writeSet, void* exceptSet, const void* timeout))
		DECLARE_METHOD(INT, IoControl, ioctlsocket, 12, (DWORD command, DWORD* argument))
		DECLARE_STATIC_METHOD(INT, WSAGetLastError, WSAGetLastError, 0, ())
		DECLARE_STATIC_METHOD(VOID, WSASetLastError, WSASetLastError, 4, (INT error))
		DECLARE_STATIC_METHOD(INT, getaddrinfo, getaddrinfo, 16, (const CHAR* node, const CHAR* service, const void* hints, void** result))
		DECLARE_STATIC_METHOD(VOID, freeaddrinfo, freeaddrinfo, 4, (void* result))
	)
}
