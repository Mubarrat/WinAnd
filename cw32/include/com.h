#pragma once

// cw32_com.hpp -- header-only COM support for MSVC, C++23, and the Windows SDK.
//
// Public interfaces are ordinary COM interfaces. Implement<Derived, ...>
// supplies QueryInterface; a host policy supplies AddRef/Release.
// This header does not provide COM registration, marshaling, proxies/stubs,
// apartment management, or a universal aggregation adapter.

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <Windows.h>
#include <Unknwn.h>
#include <inspectable.h>

#include <atomic>
#include <cassert>
#include <exception>
#include <cstddef>
#include <limits>
#include <new>
#include <tuple>
#include <type_traits>
#include <utility>

namespace cw32::com {

inline std::atomic<ULONG> g_module_objects{0};
inline std::atomic<ULONG> g_server_locks{0};

[[nodiscard]] inline bool can_unload_now() noexcept {
	return g_module_objects.load(std::memory_order_acquire) == 0 &&
		g_server_locks.load(std::memory_order_acquire) == 0;
}

[[nodiscard]] inline bool guid_equal(REFGUID left, REFGUID right) noexcept {
	return InlineIsEqualGUID(left, right) != FALSE;
}

template<class... Interfaces>
struct Chain final {};

namespace detail {
	template<class Entry>
	struct interface_list {
		using type = std::tuple<Entry>;
	};

	template<class... Interfaces>
	struct interface_list<Chain<Interfaces...>> {
		static_assert(sizeof...(Interfaces) != 0,
			"Chain must contain at least one interface.");
		using type = std::tuple<Interfaces...>;
	};

	template<class Entry>
	using interface_list_t = typename interface_list<Entry>::type;

	template<class Entry>
	inline constexpr std::size_t interface_count_v =
		std::tuple_size_v<interface_list_t<Entry>>;

	template<class Entry>
	using leaf_interface_t = std::tuple_element_t<
		interface_count_v<Entry> - 1, interface_list_t<Entry>>;

	template<class Derived, class Interface>
	HRESULT query_one(Derived* self, REFIID iid, void** result) noexcept {
		if (!guid_equal(iid, __uuidof(Interface)))
			return E_NOINTERFACE;

		*result = static_cast<Interface*>(self);
		self->AddRef();
		return S_OK;
	}

	template<class Derived, class Entry, std::size_t... Indices>
	HRESULT query_entry(
		Derived* self,
		REFIID iid,
		void** result,
		std::index_sequence<Indices...>) noexcept {

		HRESULT hr = E_NOINTERFACE;
		((hr == E_NOINTERFACE
			? hr = query_one<Derived,
				std::tuple_element_t<Indices, interface_list_t<Entry>>>(
					self, iid, result)
			: hr), ...);
		return hr;
	}

	template<class Derived, class Entry>
	HRESULT query_entry(Derived* self, REFIID iid, void** result) noexcept {
		return query_entry<Derived, Entry>(
			self, iid, result,
			std::make_index_sequence<interface_count_v<Entry>>{});
	}

	template<class Derived, class... Entries>
	HRESULT query_entries(Derived* self, REFIID iid, void** result) noexcept {
		HRESULT hr = E_NOINTERFACE;
		((hr == E_NOINTERFACE
			? hr = query_entry<Derived, Entries>(self, iid, result)
			: hr), ...);
		return hr;
	}

	struct weak_control_block {
		std::atomic<ULONG> strong{1};
		std::atomic<ULONG> weak{1}; // Implicit weak reference while target is alive.
		std::atomic<IUnknown*> target{nullptr};
		void* object = nullptr;
		void (*destroy)(void*) noexcept = nullptr;

		void add_weak() noexcept {
			weak.fetch_add(1, std::memory_order_relaxed);
		}

		void release_weak() noexcept {
			if (weak.fetch_sub(1, std::memory_order_acq_rel) == 1)
				delete this;
		}

		[[nodiscard]] bool try_add_strong() noexcept {
			ULONG current = strong.load(std::memory_order_acquire);
			while (current != 0) {
				if (current == (std::numeric_limits<ULONG>::max)())
					return false;
				if (strong.compare_exchange_weak(
					current, current + 1,
					std::memory_order_acq_rel,
					std::memory_order_acquire))
					return true;
			}
			return false;
		}

		ULONG add_strong() noexcept {
			return strong.fetch_add(1, std::memory_order_relaxed) + 1;
		}

		ULONG release_strong() noexcept {
			const ULONG remaining =
				strong.fetch_sub(1, std::memory_order_acq_rel) - 1;
			if (remaining == 0) {
				target.store(nullptr, std::memory_order_release);
				if (destroy && object)
					destroy(object);
				release_weak();
			}
			return remaining;
		}
	};

	class weak_reference final : public IWeakReference {
		std::atomic<ULONG> references_{1};
		weak_control_block* control_;

	public:
		explicit weak_reference(weak_control_block* control) noexcept
			: control_(control) {
			control_->add_weak();
		}

		~weak_reference() {
			control_->release_weak();
		}

		HRESULT STDMETHODCALLTYPE QueryInterface(
			REFIID iid, void** result) noexcept override {
			if (!result)
				return E_POINTER;
			*result = nullptr;
			if (guid_equal(iid, __uuidof(IUnknown)) ||
				guid_equal(iid, __uuidof(IWeakReference))) {
				*result = static_cast<IWeakReference*>(this);
				AddRef();
				return S_OK;
			}
			return E_NOINTERFACE;
		}

		ULONG STDMETHODCALLTYPE AddRef() noexcept override {
			return references_.fetch_add(1, std::memory_order_relaxed) + 1;
		}

		ULONG STDMETHODCALLTYPE Release() noexcept override {
			const ULONG remaining =
				references_.fetch_sub(1, std::memory_order_acq_rel) - 1;
			if (remaining == 0)
				delete this;
			return remaining;
		}

		HRESULT STDMETHODCALLTYPE Resolve(
			REFIID iid, IInspectable** result) noexcept override {
			if (!result)
				return E_POINTER;
			*result = nullptr;

			if (!control_->try_add_strong())
				return S_OK;

			IUnknown* target = control_->target.load(std::memory_order_acquire);
			const HRESULT hr = target
				? target->QueryInterface(iid, reinterpret_cast<void**>(result))
				: S_OK;
			control_->release_strong();
			return hr;
		}
	};

} // namespace detail

// Chain<IBase, IDerived> means IDerived inherits IBase. The leaf is the actual
// C++ base; QueryInterface recognizes every IID in the chain.
template<class Derived, class... Entries>
class Implement : public detail::leaf_interface_t<Entries>... {
	static_assert(sizeof...(Entries) != 0,
		"Implement requires at least one COM interface.");

protected:
	[[nodiscard]] HRESULT internal_query_interface(
		REFIID iid, void** result) noexcept {
		if (!result)
			return E_POINTER;
		*result = nullptr;

		if (guid_equal(iid, __uuidof(IUnknown))) {
			using FirstEntry = std::tuple_element_t<0, std::tuple<Entries...>>;
			using FirstLeaf = detail::leaf_interface_t<FirstEntry>;
			*result = static_cast<IUnknown*>(
				static_cast<FirstLeaf*>(static_cast<Derived*>(this)));
			static_cast<Derived*>(this)->AddRef();
			return S_OK;
		}

		return detail::query_entries<Derived, Entries...>(
			static_cast<Derived*>(this), iid, result);
	}

public:
	HRESULT STDMETHODCALLTYPE QueryInterface(
		REFIID iid, void** result) noexcept override {
		return internal_query_interface(iid, result);
	}

	ULONG STDMETHODCALLTYPE AddRef() noexcept override = 0;
	ULONG STDMETHODCALLTYPE Release() noexcept override = 0;
};

// -----------------------------------------------------------------------------
// Smart pointers
// -----------------------------------------------------------------------------

template<class T>
class weak_ptr;

template<class T>
class com_ptr {
	template<class U> friend class com_ptr;
	T* pointer_ = nullptr;

public:
	using element_type = T;

	constexpr com_ptr() noexcept = default;
	constexpr com_ptr(std::nullptr_t) noexcept {}

	explicit com_ptr(T* pointer, bool add_ref = false) noexcept
		: pointer_(pointer) {
		if (pointer_ && add_ref)
			pointer_->AddRef();
	}

	com_ptr(const com_ptr& other) noexcept : pointer_(other.pointer_) {
		if (pointer_)
			pointer_->AddRef();
	}

	template<class U>
		requires std::is_convertible_v<U*, T*>
	com_ptr(const com_ptr<U>& other) noexcept : pointer_(other.pointer_) {
		if (pointer_)
			pointer_->AddRef();
	}

	com_ptr(com_ptr&& other) noexcept
		: pointer_(std::exchange(other.pointer_, nullptr)) {}

	~com_ptr() {
		reset();
	}

	com_ptr& operator=(const com_ptr& other) noexcept {
		if (this != &other) {
			com_ptr copy(other);
			swap(copy);
		}
		return *this;
	}

	com_ptr& operator=(com_ptr&& other) noexcept {
		if (this != &other) {
			reset();
			pointer_ = std::exchange(other.pointer_, nullptr);
		}
		return *this;
	}

	void swap(com_ptr& other) noexcept {
		std::swap(pointer_, other.pointer_);
	}

	void reset() noexcept {
		if (T* old = std::exchange(pointer_, nullptr))
			old->Release();
	}

	void attach(T* pointer) noexcept {
		reset();
		pointer_ = pointer;
	}

	[[nodiscard]] T* detach() noexcept {
		return std::exchange(pointer_, nullptr);
	}

	[[nodiscard]] T** put() noexcept {
		reset();
		return &pointer_;
	}

	[[nodiscard]] void** put_void() noexcept {
		reset();
		return reinterpret_cast<void**>(&pointer_);
	}

	[[nodiscard]] T* get() const noexcept { return pointer_; }
	[[nodiscard]] T* operator->() const noexcept { return pointer_; }
	[[nodiscard]] explicit operator bool() const noexcept {
		return pointer_ != nullptr;
	}

	template<class U>
	[[nodiscard]] HRESULT as(com_ptr<U>& result) const noexcept {
		result.reset();
		return pointer_
			? pointer_->QueryInterface(__uuidof(U), result.put_void())
			: E_POINTER;
	}

	template<class U>
	[[nodiscard]] com_ptr<U> as() const noexcept {
		com_ptr<U> result;
		(void)as(result);
		return result;
	}

	[[nodiscard]] weak_ptr<T> downgrade() const noexcept;
};

template<class T>
class weak_ptr {
	com_ptr<IWeakReference> reference_;

public:
	weak_ptr() noexcept = default;
	explicit weak_ptr(com_ptr<IWeakReference> reference) noexcept
		: reference_(std::move(reference)) {}

	[[nodiscard]] com_ptr<T> lock() const noexcept {
		com_ptr<T> result;
		if (reference_)
			(void)reference_->Resolve(__uuidof(T),
				reinterpret_cast<IInspectable**>(result.put_void()));
		return result;
	}

	[[nodiscard]] explicit operator bool() const noexcept {
		return static_cast<bool>(reference_);
	}

	void reset() noexcept { reference_.reset(); }
};

template<class T>
weak_ptr<T> com_ptr<T>::downgrade() const noexcept {
	if (!pointer_)
		return {};

	com_ptr<IWeakReferenceSource> source = as<IWeakReferenceSource>();
	if (!source)
		return {};

	com_ptr<IWeakReference> reference;
	if (FAILED(source->GetWeakReference(reference.put())))
		return {};
	return weak_ptr<T>(std::move(reference));
}

// -----------------------------------------------------------------------------
// Host lifetime policies
// -----------------------------------------------------------------------------

template<class Impl>
class HeapObject final : public Impl {
	std::atomic<ULONG> references_{1};

public:
	template<class... Args>
	explicit HeapObject(Args&&... args)
		: Impl(std::forward<Args>(args)...) {
		g_module_objects.fetch_add(1, std::memory_order_relaxed);
	}

	~HeapObject() override {
		g_module_objects.fetch_sub(1, std::memory_order_release);
	}

	ULONG STDMETHODCALLTYPE AddRef() noexcept override {
		return references_.fetch_add(1, std::memory_order_relaxed) + 1;
	}

	ULONG STDMETHODCALLTYPE Release() noexcept override {
		const ULONG remaining =
			references_.fetch_sub(1, std::memory_order_acq_rel) - 1;
		if (remaining == 0)
			delete this;
		return remaining;
	}
};

template<class Impl>
class WeakHeapObject final : public Impl, public IWeakReferenceSource {
	detail::weak_control_block* control_ = nullptr;

public:
	template<class... Args>
	explicit WeakHeapObject(Args&&... args)
		: Impl(std::forward<Args>(args)...),
		  control_(new (std::nothrow) detail::weak_control_block()) {
		if (!control_)
			throw std::bad_alloc{};

		g_module_objects.fetch_add(1, std::memory_order_relaxed);
		control_->object = this;
		control_->destroy = [](void* object) noexcept {
			delete static_cast<WeakHeapObject*>(object);
		};
		// Obtain the canonical IUnknown without retaining the temporary QI ref.
		void* unknown = nullptr;
		const HRESULT hr = Impl::internal_query_interface(
			__uuidof(IUnknown), &unknown);
		if (FAILED(hr))
			std::terminate();
		control_->target.store(static_cast<IUnknown*>(unknown),
			std::memory_order_release);
		static_cast<IUnknown*>(unknown)->Release();
	}

	~WeakHeapObject() override {
		g_module_objects.fetch_sub(1, std::memory_order_release);
	}

	HRESULT STDMETHODCALLTYPE QueryInterface(
		REFIID iid, void** result) noexcept override {
		if (!result)
			return E_POINTER;
		*result = nullptr;
		if (guid_equal(iid, __uuidof(IWeakReferenceSource))) {
			*result = static_cast<IWeakReferenceSource*>(this);
			AddRef();
			return S_OK;
		}
		return Impl::internal_query_interface(iid, result);
	}

	ULONG STDMETHODCALLTYPE AddRef() noexcept override {
		return control_->add_strong();
	}

	ULONG STDMETHODCALLTYPE Release() noexcept override {
		return control_->release_strong();
	}

	HRESULT STDMETHODCALLTYPE GetWeakReference(
		IWeakReference** result) noexcept override {
		if (!result)
			return E_POINTER;
		*result = nullptr;
		auto* reference = new (std::nothrow) detail::weak_reference(control_);
		if (!reference)
			return E_OUTOFMEMORY;
		*result = reference;
		return S_OK;
	}
};

template<class Impl>
class StackObject final : public Impl {
#ifndef NDEBUG
	std::atomic<ULONG> references_{1};
#endif

public:
	template<class... Args>
	explicit StackObject(Args&&... args)
		: Impl(std::forward<Args>(args)...) {}

	ULONG STDMETHODCALLTYPE AddRef() noexcept override {
#ifndef NDEBUG
		return references_.fetch_add(1, std::memory_order_relaxed) + 1;
#else
		return 2;
#endif
	}

	ULONG STDMETHODCALLTYPE Release() noexcept override {
#ifndef NDEBUG
		const ULONG remaining =
			references_.fetch_sub(1, std::memory_order_acq_rel) - 1;
		assert(remaining >= 1 &&
			"A StackObject reference escaped its stack lifetime.");
		return remaining;
#else
		return 1;
#endif
	}
};

template<class Impl>
class GlobalObject final : public Impl {
public:
	template<class... Args>
	explicit GlobalObject(Args&&... args)
		: Impl(std::forward<Args>(args)...) {
		g_module_objects.fetch_add(1, std::memory_order_relaxed);
	}

	~GlobalObject() override {
		g_module_objects.fetch_sub(1, std::memory_order_release);
	}

	ULONG STDMETHODCALLTYPE AddRef() noexcept override { return 2; }
	ULONG STDMETHODCALLTYPE Release() noexcept override { return 1; }
};

template<class Impl, class Arena>
class ArenaObject final : public Impl {
	Arena* arena_;
	std::atomic<ULONG> references_{1};

public:
	template<class... Args>
	explicit ArenaObject(Arena& arena, Args&&... args)
		: Impl(std::forward<Args>(args)...), arena_(&arena) {}

	ULONG STDMETHODCALLTYPE AddRef() noexcept override {
		return references_.fetch_add(1, std::memory_order_relaxed) + 1;
	}

	ULONG STDMETHODCALLTYPE Release() noexcept override {
		const ULONG remaining =
			references_.fetch_sub(1, std::memory_order_acq_rel) - 1;
		if (remaining == 0) {
			Arena* arena = arena_;
			this->~ArenaObject();
			arena->deallocate(this, sizeof(ArenaObject), alignof(ArenaObject));
		}
		return remaining;
	}
};

// AggregatedObject exposes a non-delegating IUnknown to the creator. Its
// contained implementation delegates public IUnknown calls to the outer.
// The outer must retain the inner's non-delegating IUnknown for the inner's
// lifetime, as required by the COM aggregation protocol.
template<class Impl>
class AggregatedObject final : public IUnknown {
	class Inner final : public Impl {
		IUnknown* outer_;

	public:
		template<class... Args>
		explicit Inner(IUnknown* outer, Args&&... args)
			: Impl(std::forward<Args>(args)...), outer_(outer) {}

		HRESULT STDMETHODCALLTYPE QueryInterface(
			REFIID iid, void** result) noexcept override {
			return outer_->QueryInterface(iid, result);
		}

		ULONG STDMETHODCALLTYPE AddRef() noexcept override {
			return outer_->AddRef();
		}

		ULONG STDMETHODCALLTYPE Release() noexcept override {
			return outer_->Release();
		}

		HRESULT non_delegating_query_interface(
			REFIID iid, void** result) noexcept {
			return Impl::internal_query_interface(iid, result);
		}
	};

	Inner inner_;
	std::atomic<ULONG> references_{1};

public:
	template<class... Args>
	explicit AggregatedObject(IUnknown* outer, Args&&... args)
		: inner_(outer, std::forward<Args>(args)...) {
		assert(outer != nullptr);
		g_module_objects.fetch_add(1, std::memory_order_relaxed);
	}

	~AggregatedObject() {
		g_module_objects.fetch_sub(1, std::memory_order_release);
	}

	HRESULT STDMETHODCALLTYPE QueryInterface(
		REFIID iid, void** result) noexcept override {
		if (!result)
			return E_POINTER;
		*result = nullptr;
		if (guid_equal(iid, __uuidof(IUnknown))) {
			*result = static_cast<IUnknown*>(this);
			AddRef();
			return S_OK;
		}
		return inner_.non_delegating_query_interface(iid, result);
	}

	ULONG STDMETHODCALLTYPE AddRef() noexcept override {
		return references_.fetch_add(1, std::memory_order_relaxed) + 1;
	}

	ULONG STDMETHODCALLTYPE Release() noexcept override {
		const ULONG remaining =
			references_.fetch_sub(1, std::memory_order_acq_rel) - 1;
		if (remaining == 0)
			delete this;
		return remaining;
	}
};

template<class TearOffImpl, class Owner>
class TearOffObject final : public TearOffImpl {
	Owner* owner_;
	std::atomic<ULONG> references_{1};

public:
	template<class... Args>
	explicit TearOffObject(Owner* owner, Args&&... args)
		: TearOffImpl(std::forward<Args>(args)...), owner_(owner) {
		if (owner_)
			owner_->AddRef();
	}

	~TearOffObject() override {
		if (owner_)
			owner_->Release();
	}

	HRESULT STDMETHODCALLTYPE QueryInterface(
		REFIID iid, void** result) noexcept override {
		if (!result)
			return E_POINTER;
		*result = nullptr;
		const HRESULT hr = TearOffImpl::internal_query_interface(iid, result);
		return hr == E_NOINTERFACE && owner_
			? owner_->QueryInterface(iid, result)
			: hr;
	}

	ULONG STDMETHODCALLTYPE AddRef() noexcept override {
		return references_.fetch_add(1, std::memory_order_relaxed) + 1;
	}

	ULONG STDMETHODCALLTYPE Release() noexcept override {
		const ULONG remaining =
			references_.fetch_sub(1, std::memory_order_acq_rel) - 1;
		if (remaining == 0)
			delete this;
		return remaining;
	}
};

// -----------------------------------------------------------------------------
// Construction helpers
// -----------------------------------------------------------------------------

template<class Impl, class... Args>
[[nodiscard]] com_ptr<HeapObject<Impl>> make(Args&&... args) {
	return com_ptr<HeapObject<Impl>>(
		new HeapObject<Impl>(std::forward<Args>(args)...));
}

template<class Impl, class... Args>
[[nodiscard]] com_ptr<WeakHeapObject<Impl>> make_weak(Args&&... args) {
	return com_ptr<WeakHeapObject<Impl>>(
		new WeakHeapObject<Impl>(std::forward<Args>(args)...));
}

template<class Impl, class Arena, class... Args>
[[nodiscard]] com_ptr<ArenaObject<Impl, Arena>> make_in(
	Arena& arena, Args&&... args) {
	void* memory = arena.allocate(
		sizeof(ArenaObject<Impl, Arena>), alignof(ArenaObject<Impl, Arena>));
	if (!memory)
		throw std::bad_alloc{};
	try {
		return com_ptr<ArenaObject<Impl, Arena>>(
			new (memory) ArenaObject<Impl, Arena>(
				arena, std::forward<Args>(args)...));
	}
	catch (...) {
		arena.deallocate(
			memory,
			sizeof(ArenaObject<Impl, Arena>),
			alignof(ArenaObject<Impl, Arena>));
		throw;
	}
}

// ClassFactory<Impl, ClassId> is for non-aggregated coclasses. Aggregation is
// deliberately rejected here: a coclass must provide an explicit
// non-delegating construction path to implement COM aggregation correctly.
template<class Impl, const CLSID& ClassId>
class ClassFactory final : public IClassFactory {
	std::atomic<ULONG> references_{1};

public:
	ClassFactory() noexcept {
		g_module_objects.fetch_add(1, std::memory_order_relaxed);
	}

	~ClassFactory() {
		g_module_objects.fetch_sub(1, std::memory_order_release);
	}

	static constexpr REFCLSID clsid() noexcept { return ClassId; }

	HRESULT STDMETHODCALLTYPE QueryInterface(
		REFIID iid, void** result) noexcept override {
		if (!result)
			return E_POINTER;
		*result = nullptr;
		if (guid_equal(iid, __uuidof(IUnknown)) ||
			guid_equal(iid, __uuidof(IClassFactory))) {
			*result = static_cast<IClassFactory*>(this);
			AddRef();
			return S_OK;
		}
		return E_NOINTERFACE;
	}

	ULONG STDMETHODCALLTYPE AddRef() noexcept override {
		return references_.fetch_add(1, std::memory_order_relaxed) + 1;
	}

	ULONG STDMETHODCALLTYPE Release() noexcept override {
		const ULONG remaining =
			references_.fetch_sub(1, std::memory_order_acq_rel) - 1;
		if (remaining == 0)
			delete this;
		return remaining;
	}

	HRESULT STDMETHODCALLTYPE CreateInstance(
		IUnknown* outer, REFIID iid, void** result) noexcept override {
		if (!result)
			return E_POINTER;
		*result = nullptr;
		if (outer)
			return CLASS_E_NOAGGREGATION;

		try {
			auto object = make<Impl>();
			return object->QueryInterface(iid, result);
		}
		catch (const std::bad_alloc&) {
			return E_OUTOFMEMORY;
		}
		catch (...) {
			return E_FAIL;
		}
	}

	HRESULT STDMETHODCALLTYPE LockServer(BOOL lock) noexcept override {
		if (lock) {
			g_server_locks.fetch_add(1, std::memory_order_relaxed);
			return S_OK;
		}

		ULONG current = g_server_locks.load(std::memory_order_acquire);
		while (current != 0) {
			if (g_server_locks.compare_exchange_weak(
				current, current - 1,
				std::memory_order_acq_rel,
				std::memory_order_acquire))
				return S_OK;
		}
		return E_UNEXPECTED;
	}
};

template<class... Factories>
HRESULT get_class_object(
	REFCLSID class_id, REFIID iid, void** result) noexcept {
	if (!result)
		return E_POINTER;
	*result = nullptr;

	HRESULT hr = CLASS_E_CLASSNOTAVAILABLE;
	const auto try_factory = [&]<class Factory>() noexcept {
		if (hr != CLASS_E_CLASSNOTAVAILABLE)
			return;
		if (!guid_equal(class_id, Factory::clsid()))
			return;

		auto* factory = new (std::nothrow) Factory();
		if (!factory) {
			hr = E_OUTOFMEMORY;
			return;
		}
		hr = factory->QueryInterface(iid, result);
		factory->Release();
	};

	(try_factory.template operator()<Factories>(), ...);
	return hr;
}

} // namespace cw32::com
