#pragma once

// The x86 byte count includes the native first parameter. For Wnd instance
// methods that means the implicit this pointer is included in the byte count.
#if defined(_M_IX86)
	#define WIN32_SYM(name, bytes) asm("_" #name "@" #bytes)
#elif defined(__clang__) || defined(__GNUC__)
	#define WIN32_SYM(name, bytes) asm(#name)
#else
	#define WIN32_SYM(name, bytes)
#endif

#define CW32_IMPORT(Return, Name, Bytes, Parameters) \
	__declspec(dllimport) Return __stdcall Name Parameters noexcept WIN32_SYM(Name, Bytes)

// Use inside a facade when the native function's first parameter is the handle
// represented by this. Do not use this macro for APIs whose first argument is
// not that handle.
#define DECLARE_METHOD(Return, Name, Bytes, Parameters) \
	CW32_IMPORT(Return, Name, Bytes, Parameters);

// Use for APIs related to a facade but whose native first parameter is not that
// facade's handle (or which have no handle parameter).
#define DECLARE_STATIC_METHOD(Return, Name, Bytes, Parameters) \
	static CW32_IMPORT(Return, Name, Bytes, Parameters);

#define DECLARE_HANDLE_WRAPPER(Name, ...) \
	class Name : public BaseHandle \
	{ \
	public: \
		__VA_ARGS__ \
	};
