#include <com/core.h>

#include <cstdint>

namespace nt_test
{
	struct IValue : virtual cw32::nt::IObject
	{
		virtual int Value() noexcept = 0;
	};

	struct IIdentity : virtual cw32::nt::IObject
	{
		virtual int Identity() noexcept = 0;
	};

	class ValueObject : public cw32::nt::Implement<ValueObject, cw32::nt::Chain<IValue>, IIdentity>
	{
		cw32::object::reference_count references_ = 1;
	public:
		int Value() noexcept override { return 42; }
		int Identity() noexcept override { return 7; }
		cw32::object::reference_count AddRef() noexcept override { return ++references_; }
		cw32::object::reference_count Release() noexcept override { return --references_; }
	};
}

int main()
{
	auto object = cw32::nt::make_weak<nt_test::ValueObject>();
	auto weak = cw32::nt::downgrade(static_cast<nt_test::IValue*>(object.get()));
	auto value = weak.lock();
	if (!value || value->Value() != 42)
		return 1;

	void* identity = nullptr;
	if (!value->QueryInterface(cw32::nt::interface_key<nt_test::IIdentity>(), &identity))
		return 2;
	auto* typedIdentity = static_cast<nt_test::IIdentity*>(identity);
	const bool valid = typedIdentity->Identity() == 7;
	typedIdentity->Release();
	value.reset();
	object.reset();
	return valid && !weak.lock() ? 0 : 3;
}
