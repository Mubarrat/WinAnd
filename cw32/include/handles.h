#pragma once
#include "types.h"

namespace cw32
{
	// A facade is a non-owning, zero-state view over a native handle value.
	// The pointer representation is an explicit ABI convention. It does not
	// create a C++ object at the native handle address; member calls therefore
	// rely on the compiler ABI and must be validated for each target architecture.
	class BaseHandle
	{
	protected:
		BaseHandle() = delete;
		~BaseHandle() = delete;
		BaseHandle(const BaseHandle&) = delete;
		BaseHandle(BaseHandle&&) = delete;
		BaseHandle& operator=(const BaseHandle&) = delete;
		BaseHandle& operator=(BaseHandle&&) = delete;
	};

	[[nodiscard]] inline Wnd* AsWnd(void* value) noexcept { return reinterpret_cast<Wnd*>(value); }
	[[nodiscard]] inline DeviceContext* AsDeviceContext(void* value) noexcept { return reinterpret_cast<DeviceContext*>(value); }
	[[nodiscard]] inline KernelObject* AsKernelObject(void* value) noexcept { return reinterpret_cast<KernelObject*>(value); }
}
