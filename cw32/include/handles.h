#pragma once
#include "types.h"

namespace cw32
{
	// Non-owning, zero-state facade base. A native handle is not a live C++ object;
	// converting it to a facade pointer is an explicit ABI convention, not standard
	// object-lifetime-safe C++.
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


}
