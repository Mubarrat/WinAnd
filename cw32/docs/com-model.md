# Object and interface model

`cw32` provides two deliberately separate object models.

## Windows COM ABI: `cw32::com`

Include `<com.h>` (also included by `<cw32.h>`) for the COM-compatible model.
It defines SDK-independent ABI declarations in `com/abi.h` and restores the
original higher-level framework:

- `Chain` and `Implement` for interface inheritance and `QueryInterface`;
- `com_ptr` and `weak_ptr` for owning and weak references;
- `HeapObject`, `WeakHeapObject`, `StackObject`, `GlobalObject`, and
  `ArenaObject` lifetime policies;
- `AggregatedObject` and `TearOffObject`;
- `ClassFactory`, `make`, `make_weak`, `make_in`, and `get_class_object`;
- module object and server-lock accounting through `can_unload_now`.

A COM interface uses the Windows COM ABI, including `IUnknown`, GUID-based
identity, `HRESULT`, and `__stdcall`. For example:

```cpp
struct __declspec(uuid("12345678-1234-1234-1234-1234567890AB")) IExample
	: cw32::com::IUnknown
{
	virtual HRESULT __stdcall GetValue(INT* value) noexcept = 0;
};

class Example final
	: public cw32::com::Implement<Example, IExample>
{
	// Implement the interface and provide AddRef/Release,
	// or host it through cw32::com::HeapObject<Example>.
};
```

The declarations do not include Windows SDK headers. They are intended to be
ABI-compatible declarations, not a replacement for COM activation, apartment
management, marshaling, proxies/stubs, registration, or all Windows SDK COM
interfaces. The supplied `IInspectable`/weak-reference declarations cover the
interfaces needed by the restored weak-reference implementation.

## Private interface ABI: `cw32::object` and `cw32::nt`

Include `<com/core.h>` for an ABI-neutral object model. `cw32::nt` re-exports
the core templates so private NT-facing interfaces can use familiar object
techniques without inheriting `IUnknown`, using GUIDs, returning `HRESULT`, or
using COM's calling convention.

Private interfaces inherit `virtual cw32::nt::IObject`. Their identity is a
compile-time interface key rather than a GUID:

```cpp
struct IHandle : virtual cw32::nt::IObject
{
	virtual NTSTATUS QueryInformation(void* buffer) noexcept = 0;
};

struct IObjectType : virtual cw32::nt::IObject
{
	virtual ULONG_PTR TypeId() noexcept = 0;
};

class HandleImpl
	: public cw32::nt::Implement<HandleImpl, IHandle, IObjectType>
{
	// Implement the methods and AddRef/Release.
};

auto handle = cw32::nt::make<HandleImpl>();
void* result = nullptr;
const bool found = handle->QueryInterface(
	cw32::nt::interface_key<IObjectType>(), &result);
```

The private model supports interface chains, multiple interfaces, intrusive
pointers, heap and weak-heap ownership, weak resolution, stack/global/arena
lifetime policies, aggregation, and tear-off objects. The object model is
mechanics only: a subsystem defines its own status types, interface contracts,
calling conventions, synchronization rules, and ownership policy.

The default interface keys are suitable for interfaces within one linked
program image. If interfaces must be queried across independently linked DLLs,
provide a shared/exported key identity rather than relying on a module-local
key address. Neither model automatically makes an interface thread-safe; the
chosen lifetime policy and implementation must define that explicitly.

## Important limits

These are object-model templates, not a claim that every pattern is universally
safe for every interface graph. In particular, aggregation requires the outer
to own and retain the non-delegating inner identity correctly; arena objects
must be released before their arena is destroyed; stack objects must not
escape their scope; and tear-off owners must outlive all returned interface
references. The COM model also retains the usual COM identity and threading
requirements.
