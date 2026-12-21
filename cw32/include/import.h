#pragma once

// `NativeName` is the exported Windows symbol. `CppName` is the shorter,
// facade-oriented C++ member name. `Bytes` is the exact x86 stdcall stack
// size including the native first parameter (which is supplied by `this`
// for instance methods).
#if defined(_M_IX86)
	#define WIN32_SYM(name, bytes) asm("_" #name "@" #bytes)
#elif defined(__clang__) || defined(__GNUC__)
	#define WIN32_SYM(name, bytes) asm(#name)
#else
	#define WIN32_SYM(name, bytes)
#endif

#define CW32_IMPORT(Return, CppName, NativeName, Bytes, Parameters) \
	__declspec(dllimport) Return __stdcall CppName Parameters noexcept WIN32_SYM(NativeName, Bytes)

#define DECLARE_METHOD(Return, CppName, NativeName, Bytes, Parameters) \
	CW32_IMPORT(Return, CppName, NativeName, Bytes, Parameters);

#define DECLARE_STATIC_METHOD(Return, CppName, NativeName, Bytes, Parameters) \
	static CW32_IMPORT(Return, CppName, NativeName, Bytes, Parameters);

#define DECLARE_HANDLE_WRAPPER(Name, ...) \
	class Name : public BaseHandle \
	{ \
	public: \
		__VA_ARGS__ \
	};
