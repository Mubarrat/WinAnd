#include <cw32.h>
#include <type_traits>
#include <com.h>
#include <com/core.h>

using namespace cw32;

static_assert(std::is_empty_v<Wnd>);
static_assert(std::is_empty_v<DeviceContext>);
static_assert(std::is_empty_v<KernelObject>);
static_assert(!std::is_default_constructible_v<Wnd>);
static_assert(!std::is_destructible_v<Wnd>);
static_assert(sizeof(BOOL) == 4);
static_assert(sizeof(DWORD) == 4);
static_assert(sizeof(POINT) == 8);
static_assert(sizeof(RECT) == 16);
static_assert(sizeof(GUID) == 16);

// C++ facade names are intentionally independent from native export names.
static_assert(std::is_same_v<decltype(&Wnd::Show), BOOL (Wnd::*)(INT) noexcept>);
static_assert(std::is_same_v<decltype(&Wnd::GetParent), Wnd* (Wnd::*)() noexcept>);
static_assert(std::is_same_v<decltype(&Wnd::Find), Wnd* (*)(const WCHAR*, const WCHAR*) noexcept>);
static_assert(std::is_same_v<decltype(&Process::GetId), DWORD (Process::*)() noexcept>);
static_assert(std::is_same_v<decltype(&RegistryKey::Open), LONG (RegistryKey::*)(const WCHAR*, DWORD, ACCESS_MASK, RegistryKey**) noexcept>);

namespace private_nt_test
{
	struct IBase : virtual cw32::nt::IObject
	{
		virtual int BaseValue() noexcept = 0;
	};

	struct IDerived : virtual IBase
	{
		virtual int DerivedValue() noexcept = 0;
	};

	struct IExtra : virtual cw32::nt::IObject
	{
		virtual int ExtraValue() noexcept = 0;
	};

	class Object final : public cw32::nt::Implement<Object, cw32::nt::Chain<IBase, IDerived>, IExtra>
	{
		std::uint32_t references_ = 1;
	public:
		int BaseValue() noexcept override { return 1; }
		int DerivedValue() noexcept override { return 2; }
		int ExtraValue() noexcept override { return 3; }
		cw32::object::reference_count AddRef() noexcept override { return ++references_; }
		cw32::object::reference_count Release() noexcept override { return --references_; }
	};
}


namespace private_nt_test
{
	struct IWeakTest : virtual cw32::nt::IObject
	{
		virtual int Value() noexcept = 0;
	};

	class WeakImpl : public cw32::nt::Implement<WeakImpl, IWeakTest>
	{
		std::uint32_t references_ = 1;
	public:
		int Value() noexcept override { return 42; }
		cw32::object::reference_count AddRef() noexcept override { return ++references_; }
		cw32::object::reference_count Release() noexcept override { return --references_; }
	};
}

struct __declspec(uuid("12345678-1234-1234-1234-1234567890AB")) IComTest : cw32::com::IUnknown
{
	virtual HRESULT __stdcall Value(INT* value) noexcept = 0;
};

class ComTestImpl : public cw32::com::Implement<ComTestImpl, IComTest>
{
	ULONG references_ = 1;
public:
	HRESULT __stdcall Value(INT* value) noexcept override { if (!value) return cw32::com::E_POINTER; *value = 7; return cw32::com::S_OK; }
	ULONG __stdcall AddRef() noexcept override { return ++references_; }
	ULONG __stdcall Release() noexcept override { return --references_; }
};

class InspectableImpl : public cw32::com::Implement<InspectableImpl, cw32::com::IInspectable>
{
	ULONG references_ = 1;
public:
	HRESULT __stdcall GetIids(ULONG* count, GUID** iids) noexcept override { if (!count || !iids) return cw32::com::E_POINTER; *count = 0; *iids = nullptr; return cw32::com::S_OK; }
	HRESULT __stdcall GetRuntimeClassName(void** name) noexcept override { if (!name) return cw32::com::E_POINTER; *name = nullptr; return cw32::com::S_OK; }
	HRESULT __stdcall GetTrustLevel(INT* level) noexcept override { if (!level) return cw32::com::E_POINTER; *level = 0; return cw32::com::S_OK; }
	ULONG __stdcall AddRef() noexcept override { return ++references_; }
	ULONG __stdcall Release() noexcept override { return --references_; }
};

static_assert(std::is_class_v<cw32::com::IUnknown>);
static_assert(std::is_class_v<cw32::com::IWeakReference>);
static_assert(std::is_class_v<cw32::com::IWeakReferenceSource>);
static_assert(std::is_class_v<cw32::com::IStream>);
static_assert(std::is_same_v<decltype(&cw32::com::IUnknown::AddRef), ULONG (cw32::com::IUnknown::*)() noexcept>);

struct TestArena
{
	void* allocate(std::size_t size, std::size_t alignment) { return ::operator new(size, std::align_val_t(alignment)); }
	void deallocate(void* memory, std::size_t, std::size_t alignment) noexcept { ::operator delete(memory, std::align_val_t(alignment)); }
};

int main()
{
	private_nt_test::Object object;
	private_nt_test::WeakImpl stackImplementation;
	cw32::nt::StackObject<private_nt_test::WeakImpl> stackObject;
	cw32::nt::GlobalObject<private_nt_test::WeakImpl> globalObject;
	TestArena arena;
	cw32::nt::ArenaObject<private_nt_test::WeakImpl, TestArena> arenaObject(arena);
	cw32::nt::AggregatedObject<private_nt_test::WeakImpl> aggregate(&object);
	cw32::nt::TearOffObject<private_nt_test::WeakImpl, private_nt_test::Object> tearOff(&object);
	void* queried = nullptr;
	const bool found = object.QueryInterface(cw32::nt::interface_key<private_nt_test::IBase>(), &queried);
	if (!found || !queried)
		return 1;
	auto weakObject = cw32::nt::make_weak<private_nt_test::WeakImpl>();
	auto weak = cw32::nt::downgrade(static_cast<private_nt_test::IWeakTest*>(weakObject.get()));
	auto locked = weak.lock();
	if (!locked || locked->Value() != 42)
		return 2;
	locked.reset();
	weakObject.reset();
	if (weak.lock())
		return 3;
	auto comObject = cw32::com::make<ComTestImpl>();
	cw32::com::com_ptr<IComTest> comInterface;
	if (comObject->QueryInterface(__uuidof(IComTest), comInterface.put_void()) != cw32::com::S_OK)
		return 4;
	INT value = 0;
	if (comInterface->Value(&value) != cw32::com::S_OK || value != 7)
		return 5;
	auto inspectable = cw32::com::make_weak<InspectableImpl>();
	cw32::com::com_ptr<cw32::com::IWeakReferenceSource> weakSource;
	if (inspectable.as(weakSource) != cw32::com::S_OK)
		return 6;
	cw32::com::com_ptr<cw32::com::IWeakReference> weakReference;
	if (weakSource->GetWeakReference(weakReference.put()) != cw32::com::S_OK)
		return 7;
	cw32::com::com_ptr<cw32::com::IInspectable> resolved;
	if (weakReference->Resolve(__uuidof(cw32::com::IInspectable), resolved.put()) != cw32::com::S_OK || !resolved)
		return 8;
	return 0;
}
