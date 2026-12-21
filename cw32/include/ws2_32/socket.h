#pragma once
#include "../handles.h"
#include "../import.h"
#pragma comment(lib, "ws2_32.lib")

namespace cw32
{
	class Network : public BaseHandle
	{
	public:
		DECLARE_STATIC_METHOD(INT, WSAStartup, 8, (WORD version, void* data))
		DECLARE_STATIC_METHOD(INT, WSACleanup, 0, ())
		DECLARE_STATIC_METHOD(Socket*, socket, 12, (INT addressFamily, INT type, INT protocol))
		DECLARE_STATIC_METHOD(INT, closesocket, 4, (Socket* socketHandle))
		DECLARE_STATIC_METHOD(INT, shutdown, 8, (Socket* socketHandle, INT how))
	};
}
