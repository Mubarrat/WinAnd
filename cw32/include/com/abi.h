#pragma once
#include "../types.h"

namespace cw32::com
{
	using REFIID = const GUID&;
	using REFGUID = const GUID&;
	using REFCLSID = const GUID&;
	using CLSID = GUID;

	inline constexpr HRESULT S_OK = 0;
	inline constexpr HRESULT S_FALSE = 1;
	inline constexpr HRESULT E_NOINTERFACE = static_cast<HRESULT>(0x80004002u);
	inline constexpr HRESULT E_POINTER = static_cast<HRESULT>(0x80004003u);
	inline constexpr HRESULT E_OUTOFMEMORY = static_cast<HRESULT>(0x8007000Eu);
	inline constexpr HRESULT E_FAIL = static_cast<HRESULT>(0x80004005u);
	inline constexpr HRESULT E_UNEXPECTED = static_cast<HRESULT>(0x8000FFFFu);
	inline constexpr HRESULT CLASS_E_NOAGGREGATION = static_cast<HRESULT>(0x80040110u);
	inline constexpr HRESULT CLASS_E_CLASSNOTAVAILABLE = static_cast<HRESULT>(0x80040111u);

	[[nodiscard]] constexpr bool FAILED(HRESULT value) noexcept { return value < 0; }
	[[nodiscard]] constexpr bool SUCCEEDED(HRESULT value) noexcept { return value >= 0; }

	struct __declspec(uuid("00000000-0000-0000-C000-000000000046")) IUnknown
	{
		virtual HRESULT __stdcall QueryInterface(REFIID interfaceId, void** result) noexcept = 0;
		virtual ULONG __stdcall AddRef() noexcept = 0;
		virtual ULONG __stdcall Release() noexcept = 0;
	protected:
		~IUnknown() = default;
	};

	struct __declspec(uuid("00000001-0000-0000-C000-000000000046")) IClassFactory : IUnknown
	{
		virtual HRESULT __stdcall CreateInstance(IUnknown* outer, REFIID interfaceId, void** result) noexcept = 0;
		virtual HRESULT __stdcall LockServer(BOOL lock) noexcept = 0;
	};

	struct __declspec(uuid("0C733A30-2A1C-11CE-ADE5-00AA0044773D")) ISequentialStream : IUnknown
	{
		virtual HRESULT __stdcall Read(void* buffer, ULONG bytesToRead, ULONG* bytesRead) noexcept = 0;
		virtual HRESULT __stdcall Write(const void* buffer, ULONG bytesToWrite, ULONG* bytesWritten) noexcept = 0;
	};

	struct ULARGE_INTEGER { ULONGLONG quadPart; };

	struct STATSTG
	{
		WCHAR* name;
		DWORD type;
		ULARGE_INTEGER size;
		FILETIME modificationTime;
		FILETIME creationTime;
		FILETIME accessTime;
		DWORD mode;
		DWORD locksSupported;
		CLSID classId;
		DWORD stateBits;
		DWORD reserved;
	};

	struct __declspec(uuid("0000000C-0000-0000-C000-000000000046")) IStream : ISequentialStream
	{
		virtual HRESULT __stdcall Seek(LARGE_INTEGER move, DWORD origin, ULARGE_INTEGER* newPosition) noexcept = 0;
		virtual HRESULT __stdcall SetSize(ULARGE_INTEGER size) noexcept = 0;
		virtual HRESULT __stdcall CopyTo(IStream* destination, ULARGE_INTEGER count, ULARGE_INTEGER* read, ULARGE_INTEGER* written) noexcept = 0;
		virtual HRESULT __stdcall Commit(DWORD flags) noexcept = 0;
		virtual HRESULT __stdcall Revert() noexcept = 0;
		virtual HRESULT __stdcall LockRegion(ULARGE_INTEGER offset, ULARGE_INTEGER count, DWORD lockType) noexcept = 0;
		virtual HRESULT __stdcall UnlockRegion(ULARGE_INTEGER offset, ULARGE_INTEGER count, DWORD lockType) noexcept = 0;
		virtual HRESULT __stdcall Stat(STATSTG* stat, DWORD flags) noexcept = 0;
		virtual HRESULT __stdcall Clone(IStream** stream) noexcept = 0;
	};

	struct __declspec(uuid("AF86E2E0-B12D-4C6A-9C5A-D7AA65101E90")) IInspectable : IUnknown
	{
		virtual HRESULT __stdcall GetIids(ULONG* count, GUID** iids) noexcept = 0;
		virtual HRESULT __stdcall GetRuntimeClassName(void** className) noexcept = 0;
		virtual HRESULT __stdcall GetTrustLevel(INT* trustLevel) noexcept = 0;
	};

	struct __declspec(uuid("00000037-0000-0000-C000-000000000046")) IWeakReference : IUnknown
	{
		virtual HRESULT __stdcall Resolve(REFIID interfaceId, IInspectable** object) noexcept = 0;
	};

	struct __declspec(uuid("00000038-0000-0000-C000-000000000046")) IWeakReferenceSource : IUnknown
	{
		virtual HRESULT __stdcall GetWeakReference(IWeakReference** reference) noexcept = 0;
	};

}
