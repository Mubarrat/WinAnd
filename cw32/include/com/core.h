#pragma once

// ABI-neutral intrusive object mechanics. These interfaces do not use GUIDs,
// IUnknown, HRESULT, or the Windows COM calling convention.
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <cassert>
#include <new>
#include <type_traits>
#include <tuple>
#include <utility>

namespace cw32::object
{
	using reference_count = std::uint32_t;

	struct IObject
	{
		virtual bool QueryInterface(const void* interfaceKey, void** result) noexcept = 0;
		virtual reference_count AddRef() noexcept = 0;
		virtual reference_count Release() noexcept = 0;
	protected:
		~IObject() = default;
	};

	template<class Interface>
	[[nodiscard]] inline const void* interface_key() noexcept
	{
		static constinit const unsigned char key = 0;
		return &key;
	}

	template<class... Interfaces>
	struct Chain final {};

	namespace detail
	{
		template<class Entry>
		struct interface_list { using type = std::tuple<Entry>; };

		template<class... Interfaces>
		struct interface_list<Chain<Interfaces...>> { using type = std::tuple<Interfaces...>; };

		template<class Entry>
		struct entry_leaf
		{
			using type = Entry;
		};

		template<class... Interfaces>
		struct entry_leaf<Chain<Interfaces...>>
		{
			static_assert(sizeof...(Interfaces) != 0);
			using type = std::tuple_element_t<sizeof...(Interfaces) - 1, std::tuple<Interfaces...>>;
		};

		template<class Entry>
		using entry_leaf_t = typename entry_leaf<Entry>::type;

		template<class... Entries>
		struct flatten;

		template<>
		struct flatten<> { using type = std::tuple<>; };

		template<class First, class... Rest>
		struct flatten<First, Rest...>
		{
			using type = decltype(std::tuple_cat(
				std::declval<typename interface_list<First>::type>(),
				std::declval<typename flatten<Rest...>::type>()));
		};
	}

	template<class Derived, class... Entries>
	class Implement : public detail::entry_leaf_t<Entries>...
	{
		static_assert(sizeof...(Entries) != 0);
		using interfaces = typename detail::flatten<Entries...>::type;
		using first_interface = std::tuple_element_t<0, interfaces>;

		template<std::size_t... I>
		bool query(const void* key, void** result, std::index_sequence<I...>) noexcept
		{
			return (query_one<std::tuple_element_t<I, interfaces>>(key, result) || ...);
		}

		template<class Interface>
		bool query_one(const void* key, void** result) noexcept
		{
			if (key != interface_key<Interface>())
				return false;
			*result = static_cast<Interface*>(static_cast<Derived*>(this));
			static_cast<Derived*>(this)->AddRef();
			return true;
		}

	public:
		bool QueryInterface(const void* key, void** result) noexcept override
		{
			if (!result)
				return false;
			*result = nullptr;
			if (key == interface_key<IObject>())
			{
				*result = static_cast<IObject*>(static_cast<first_interface*>(static_cast<Derived*>(this)));
				static_cast<Derived*>(this)->AddRef();
				return true;
			}
			return query(key, result, std::make_index_sequence<std::tuple_size_v<interfaces>>{});
		}
	};

	template<class T>
	class ptr
	{
		T* value_ = nullptr;
	public:
		ptr() noexcept = default;
		explicit ptr(T* value, bool addReference = false) noexcept : value_(value) { if (value_ && addReference) value_->AddRef(); }
		ptr(const ptr& other) noexcept : ptr(other.value_, true) {}
		ptr(ptr&& other) noexcept : value_(std::exchange(other.value_, nullptr)) {}
		~ptr() { reset(); }
		ptr& operator=(ptr other) noexcept { swap(other); return *this; }
		void swap(ptr& other) noexcept { std::swap(value_, other.value_); }
		void reset() noexcept { if (auto* old = std::exchange(value_, nullptr)) old->Release(); }
		[[nodiscard]] T* get() const noexcept { return value_; }
		[[nodiscard]] T* operator->() const noexcept { return value_; }
		[[nodiscard]] explicit operator bool() const noexcept { return value_ != nullptr; }
		[[nodiscard]] T* detach() noexcept { return std::exchange(value_, nullptr); }
	};

	template<class Impl>
	class HeapObject : public Impl
	{
		std::atomic<reference_count> references_{1};
	public:
		template<class... Args>
		explicit HeapObject(Args&&... args) : Impl(std::forward<Args>(args)...) {}
		reference_count AddRef() noexcept override { return references_.fetch_add(1, std::memory_order_relaxed) + 1; }
		reference_count Release() noexcept override
		{
			const auto remaining = references_.fetch_sub(1, std::memory_order_acq_rel) - 1;
			if (remaining == 0) delete this;
			return remaining;
		}
	};

	struct IWeakReference : virtual IObject
	{
		virtual bool Resolve(const void* interfaceKey, void** result) noexcept = 0;
	};

	struct IWeakReferenceSource : virtual IObject
	{
		virtual bool GetWeakReference(IWeakReference** result) noexcept = 0;
	};

	namespace detail
	{
		struct weak_control_block
		{
			std::atomic<reference_count> strong{1};
			std::atomic<reference_count> weak{1};
			std::atomic<IObject*> target{nullptr};
			void* object = nullptr;
			void (*destroy)(void*) noexcept = nullptr;

			void add_weak() noexcept { weak.fetch_add(1, std::memory_order_relaxed); }
			void release_weak() noexcept
			{
				if (weak.fetch_sub(1, std::memory_order_acq_rel) == 1)
					delete this;
			}
			bool try_add_strong() noexcept
			{
				auto count = strong.load(std::memory_order_acquire);
				while (count != 0)
				{
					if (count == (std::numeric_limits<reference_count>::max)())
						return false;
					if (strong.compare_exchange_weak(count, count + 1, std::memory_order_acq_rel, std::memory_order_acquire))
						return true;
				}
				return false;
			}
			reference_count release_strong() noexcept
			{
				const auto remaining = strong.fetch_sub(1, std::memory_order_acq_rel) - 1;
				if (remaining == 0)
				{
					target.store(nullptr, std::memory_order_release);
					if (destroy && object)
						destroy(object);
					release_weak();
				}
				return remaining;
			}
		};

		class weak_reference final : public IWeakReference
		{
			std::atomic<reference_count> references_{1};
			weak_control_block* control_;
		public:
			explicit weak_reference(weak_control_block* control) noexcept : control_(control) { control_->add_weak(); }
			~weak_reference() { control_->release_weak(); }
			bool QueryInterface(const void* key, void** result) noexcept override
			{
				if (!result) return false;
				*result = nullptr;
				if (key != interface_key<IObject>() && key != interface_key<IWeakReference>()) return false;
				*result = static_cast<IWeakReference*>(this);
				AddRef();
				return true;
			}
			reference_count AddRef() noexcept override { return references_.fetch_add(1, std::memory_order_relaxed) + 1; }
			reference_count Release() noexcept override
			{
				const auto remaining = references_.fetch_sub(1, std::memory_order_acq_rel) - 1;
				if (remaining == 0) delete this;
				return remaining;
			}
			bool Resolve(const void* key, void** result) noexcept override
			{
				if (!result) return false;
				*result = nullptr;
				if (!control_->try_add_strong()) return false;
				IObject* target = control_->target.load(std::memory_order_acquire);
				const bool resolved = target && target->QueryInterface(key, result);
				control_->release_strong();
				return resolved;
			}
		};
	}

	template<class Impl>
	class WeakHeapObject : public Impl, public IWeakReferenceSource
	{
		detail::weak_control_block* control_;
	public:
		template<class... Args>
		 explicit WeakHeapObject(Args&&... args) : Impl(std::forward<Args>(args)...), control_(new detail::weak_control_block())
		{
			control_->object = this;
			control_->destroy = [](void* object) noexcept { delete static_cast<WeakHeapObject*>(object); };
			control_->target.store(static_cast<IObject*>(static_cast<Impl*>(this)), std::memory_order_release);
		}
		bool QueryInterface(const void* key, void** result) noexcept override
		{
			if (!result) return false;
			*result = nullptr;
			if (key == interface_key<IWeakReferenceSource>())
			{
				*result = static_cast<IWeakReferenceSource*>(this);
				AddRef();
				return true;
			}
			return Impl::QueryInterface(key, result);
		}
		reference_count AddRef() noexcept override
			{ return control_->strong.fetch_add(1, std::memory_order_relaxed) + 1; }
		reference_count Release() noexcept override { return control_->release_strong(); }
		bool GetWeakReference(IWeakReference** result) noexcept override
		{
			if (!result) return false;
			*result = new (std::nothrow) detail::weak_reference(control_);
			return *result != nullptr;
		}
	};

	template<class T>
	class weak_ptr
	{
		ptr<IWeakReference> reference_;
	public:
		weak_ptr() noexcept = default;
		explicit weak_ptr(ptr<IWeakReference> reference) noexcept : reference_(std::move(reference)) {}
		[[nodiscard]] ptr<T> lock() const noexcept
		{
			void* value = nullptr;
			if (!reference_ || !reference_->Resolve(interface_key<T>(), &value)) return {};
			return ptr<T>(static_cast<T*>(value));
		}
		[[nodiscard]] explicit operator bool() const noexcept { return static_cast<bool>(reference_); }
		void reset() noexcept { reference_.reset(); }
	};

	template<class T>
	[[nodiscard]] weak_ptr<T> downgrade(T* object) noexcept
	{
		if (!object) return {};
		void* sourceValue = nullptr;
		if (!object->QueryInterface(interface_key<IWeakReferenceSource>(), &sourceValue)) return {};
		auto* source = static_cast<IWeakReferenceSource*>(sourceValue);
		IWeakReference* reference = nullptr;
		const bool created = source->GetWeakReference(&reference);
		source->Release();
		return created ? weak_ptr<T>(ptr<IWeakReference>(reference)) : weak_ptr<T>{};
	}

	template<class Impl, class... Args>
	[[nodiscard]] ptr<HeapObject<Impl>> make(Args&&... args)
	{
		return ptr<HeapObject<Impl>>(new HeapObject<Impl>(std::forward<Args>(args)...));
	}

	template<class Impl, class... Args>
	[[nodiscard]] ptr<WeakHeapObject<Impl>> make_weak(Args&&... args)
	{
		return ptr<WeakHeapObject<Impl>>(new WeakHeapObject<Impl>(std::forward<Args>(args)...));
	}

	template<class Impl>
	class StackObject : public Impl
	{
	#ifndef NDEBUG
		std::atomic<reference_count> references_{1};
	#endif
	public:
		template<class... Args> explicit StackObject(Args&&... args) : Impl(std::forward<Args>(args)...) {}
		reference_count AddRef() noexcept override
		{
		#ifndef NDEBUG
			return references_.fetch_add(1, std::memory_order_relaxed) + 1;
		#else
			return 2;
		#endif
		}
		reference_count Release() noexcept override
		{
		#ifndef NDEBUG
			const auto remaining = references_.fetch_sub(1, std::memory_order_acq_rel) - 1;
			assert(remaining >= 1 && "A StackObject reference escaped its stack lifetime.");
			return remaining;
		#else
			return 1;
		#endif
		}
	};

	template<class Impl>
	class GlobalObject : public Impl
	{
	public:
		template<class... Args> explicit GlobalObject(Args&&... args) : Impl(std::forward<Args>(args)...) {}
		reference_count AddRef() noexcept override { return 2; }
		reference_count Release() noexcept override { return 1; }
	};

	template<class Impl, class Arena>
	class ArenaObject : public Impl
	{
		Arena* arena_;
		std::atomic<reference_count> references_{1};
	public:
		template<class... Args> explicit ArenaObject(Arena& arena, Args&&... args) : Impl(std::forward<Args>(args)...), arena_(&arena) {}
		reference_count AddRef() noexcept override { return references_.fetch_add(1, std::memory_order_relaxed) + 1; }
		reference_count Release() noexcept override
		{
			const auto remaining = references_.fetch_sub(1, std::memory_order_acq_rel) - 1;
			if (remaining == 0) { auto* arena = arena_; this->~ArenaObject(); arena->deallocate(this, sizeof(ArenaObject), alignof(ArenaObject)); }
			return remaining;
		}
	};

	// An aggregated private object exposes a non-delegating IObject to its
	// creator. Its implemented interfaces delegate identity and lifetime to
	// the outer object, just like COM aggregation without COM's GUID ABI.
	template<class Impl>
	class AggregatedObject final : public IObject
	{
		class Inner final : public Impl
		{
			IObject* outer_;
		public:
			template<class... Args> explicit Inner(IObject* outer, Args&&... args) : Impl(std::forward<Args>(args)...), outer_(outer) {}
			bool QueryInterface(const void* key, void** result) noexcept override { return outer_->QueryInterface(key, result); }
			reference_count AddRef() noexcept override { return outer_->AddRef(); }
			reference_count Release() noexcept override { return outer_->Release(); }
			bool non_delegating_query_interface(const void* key, void** result) noexcept { return Impl::QueryInterface(key, result); }
		};

		Inner inner_;
		std::atomic<reference_count> references_{1};
	public:
		template<class... Args> explicit AggregatedObject(IObject* outer, Args&&... args) : inner_(outer, std::forward<Args>(args)...) { assert(outer != nullptr); }
		bool QueryInterface(const void* key, void** result) noexcept override
		{
			if (!result) return false;
			*result = nullptr;
			if (key == interface_key<IObject>()) { *result = static_cast<IObject*>(this); AddRef(); return true; }
			return inner_.non_delegating_query_interface(key, result);
		}
		reference_count AddRef() noexcept override { return references_.fetch_add(1, std::memory_order_relaxed) + 1; }
		reference_count Release() noexcept override
		{
			const auto remaining = references_.fetch_sub(1, std::memory_order_acq_rel) - 1;
			if (remaining == 0) delete this;
			return remaining;
		}
		[[nodiscard]] IObject* non_delegating_unknown() noexcept { return this; }
	};

	template<class TearOffImpl, class Owner>
	class TearOffObject : public TearOffImpl
	{
		Owner* owner_;
		std::atomic<reference_count> references_{1};
	public:
		template<class... Args> explicit TearOffObject(Owner* owner, Args&&... args) : TearOffImpl(std::forward<Args>(args)...), owner_(owner) { if (owner_) owner_->AddRef(); }
		~TearOffObject() { if (owner_) owner_->Release(); }
		bool QueryInterface(const void* key, void** result) noexcept override
		{
			if (TearOffImpl::QueryInterface(key, result)) return true;
			return owner_ && owner_->QueryInterface(key, result);
		}
		reference_count AddRef() noexcept override { return references_.fetch_add(1, std::memory_order_relaxed) + 1; }
		reference_count Release() noexcept override
		{
			const auto remaining = references_.fetch_sub(1, std::memory_order_acq_rel) - 1;
			if (remaining == 0) delete this;
			return remaining;
		}
	};
}

// A private subsystem can opt into COM-like mechanics without implementing
// Microsoft's COM ABI. For example, namespace cw32::nt can alias these types.
namespace cw32::nt
{
	using IObject = ::cw32::object::IObject;
	template<class... Interfaces> using Chain = ::cw32::object::Chain<Interfaces...>;
	template<class Derived, class... Interfaces> using Implement = ::cw32::object::Implement<Derived, Interfaces...>;
	template<class T> using ptr = ::cw32::object::ptr<T>;
	template<class Impl> using HeapObject = ::cw32::object::HeapObject<Impl>;
	template<class Impl> using WeakHeapObject = ::cw32::object::WeakHeapObject<Impl>;
	template<class T> using weak_ptr = ::cw32::object::weak_ptr<T>;
	template<class Impl> using StackObject = ::cw32::object::StackObject<Impl>;
	template<class Impl> using GlobalObject = ::cw32::object::GlobalObject<Impl>;
	template<class Impl, class Arena> using ArenaObject = ::cw32::object::ArenaObject<Impl, Arena>;
	template<class TearOffImpl, class Owner> using TearOffObject = ::cw32::object::TearOffObject<TearOffImpl, Owner>;
	template<class Impl> using AggregatedObject = ::cw32::object::AggregatedObject<Impl>;
	using IWeakReference = ::cw32::object::IWeakReference;
	using IWeakReferenceSource = ::cw32::object::IWeakReferenceSource;
	template<class Interface> [[nodiscard]] inline const void* interface_key() noexcept { return ::cw32::object::interface_key<Interface>(); }
	template<class T> [[nodiscard]] inline weak_ptr<T> downgrade(T* object) noexcept { return ::cw32::object::downgrade(object); }
	template<class Impl, class... Args> [[nodiscard]] inline auto make(Args&&... args) { return ::cw32::object::make<Impl>(std::forward<Args>(args)...); }
	template<class Impl, class... Args> [[nodiscard]] inline auto make_weak(Args&&... args) { return ::cw32::object::make_weak<Impl>(std::forward<Args>(args)...); }
}
