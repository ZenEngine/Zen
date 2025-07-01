#pragma once
#include <ZnMinimalCore/AssertionMacros.h>
#include <memory_resource>
#include <memory>
#include <cstdint>
#include <algorithm>
#include <initializer_list>

namespace zen
{
	namespace inplace_vector_detail
	{
		template<typename T, typename Allocator>
		struct StorageView
		{
			using pointer = T*;
			using size_type = typename std::allocator_traits<Allocator>::size_type;



			pointer data;
			size_type size;
			size_type capacity;
		};

		// トリビアルか非トリビアルかで分岐した方がよい。
		// 0かどうかも。

		// Storage for Trivial
		template<typename T, int32_t Capacity, typename Allocator>
		struct Storage
		{
			using pointer = T*;
			using const_pointer = const T*;
			using reference = T&;
			using size_type = typename std::allocator_traits<Allocator>::size_type;

			pointer GetInplaceData() { return reinterpret_cast<pointer>(_data.inplaced.inlinedData); }
			const_pointer GetInplaceData() const { return reinterpret_cast<const_pointer>(_data.inplaced.inlinedData); }
			pointer GetAllocatedData() { return _data.allocated.allocatedData; }
			const_pointer GetAllocatedData() const { return _data.allocated.allocatedData; }

			size_type GetAllocatedCapacity() const { return _data.allocated.capacity; }
			size_type GetInplaceCapacity() const { return OptimalInlinedSize; }
			/// 配列のサイズを取得します。
			size_type GetSize() const { return _sizeAndIsAllocated >> 1; }
			/// 外部のアロケーションがあるかどうか。
			bool IsAllocated() const { return _sizeAndIsAllocated & 1;  }

			void SetIsAllocated() {
				_sizeAndIsAllocated |= static_cast<size_type>(1);
			}

			static size_type ComputeNewCapacity(size_type currentCapacity)
			{
				return (currentCapacity > 0) ? (2 * currentCapacity) : 1;
			}

			void AddSize(size_type count)
			{
				_sizeAndIsAllocated += count << size_type(1);
			}

			void DeallocateIfAllocated()
			{
				if (IsAllocated())
				{
					std::allocator_traits<Allocator>::deallocate(_allocator, GetAllocatedData(), GetAllocatedCapacity());
				}
			}

			[[no_unique_address]] Allocator _allocator;

			/// サイズと最下位ビットにアロケートしているかどうかのフラグを持っているもの。
			size_type _sizeAndIsAllocated = 0;

			operator StorageView<T, Allocator>()
			{
				return IsAllocated()
					? StorageView<T, Allocator>{ .data = GetAllocatedData(), .size = GetSize(), .capacity = GetAllocatedCapacity() }
					: StorageView<T, Allocator>{ .data = GetInplaceData(), .size = GetSize(), .capacity = GetInplaceCapacity() };
			}

			struct Allocated
			{
				pointer allocatedData;
				size_type capacity;
			};

			static constexpr size_t OptimalInlinedSize =
				(std::max)((size_t)Capacity, sizeof(Allocated) / sizeof(T));

			struct Inlined {
				alignas(T) unsigned char inlinedData[sizeof(T[OptimalInlinedSize])];
			};

			union Data
			{
				/// 外部にアロケートされている場合、こちらが利用されます。
				Allocated allocated;
				Inlined inplaced;
			} _data;

			template <class... Args>
			void EmplaceBack(Args&&... args)
			{
				StorageView<T, Allocator> sv = *this;
				if (sv.size < sv.capacity)
				{
					std::construct_at(sv.data + sv.size, std::forward<Args>(args)...);
					AddSize(1);
				}
				else
				{
					const size_type newCapacity{ ComputeNewCapacity(sv.capacity) };
					pointer newBegin{ std::allocator_traits<Allocator>::allocate(_allocator, newCapacity) };
					std::uninitialized_move_n(sv.data, sv.size, newBegin);
					std::construct_at(newBegin + sv.size, std::forward<Args>(args)...);
					std::destroy_n(sv.data, sv.size);
					DeallocateIfAllocated();
					_data.allocated.allocatedData = newBegin;
					AddSize(1);
					_data.allocated.capacity = newCapacity;
					SetIsAllocated();
				}
			}
		};
	}

	/// インプレースストレージを持つ配列
	/// 任意の容量まで動的なメモリ割り当てが行われない。
	template<typename T, std::int32_t Capacity, typename Allocator = std::allocator<T>>
	class InplaceVector
	{
		using Storage_t = inplace_vector_detail::Storage<T, Capacity, Allocator>;

	public:
		using allocator_type = Allocator;
		using reference = T&;
		using const_reference = const T&;
		using size_type = int32_t;
		using pointer = typename Storage_t::pointer;
		using const_pointer = typename Storage_t::const_pointer;
		static_assert(Capacity > 0, "`zen::InplaceVector` requires an inplaced capacity.");

		InplaceVector() = default;

		explicit InplaceVector(const allocator_type&)
		{

		}

		InplaceVector(std::initializer_list<T> ilist)
		{
			pointer constructData;
			if (ilist.size() > _storage.GetInplaceCapacity())
			{
				const size_type newCapacity = Storage_t::ComputeNewCapacity(_storage.GetInplaceCapacity());
				constructData = _storage._data.allocated.allocatedData = std::allocator_traits<Allocator>::allocate(_storage._allocator, newCapacity);
				_storage._data.allocated.capacity = newCapacity;
				_storage.SetIsAllocated();
			}
			else
			{
				constructData = _storage.GetInplaceData();
			}
			std::uninitialized_copy_n(ilist.begin(), ilist.size(), constructData);
			_storage.AddSize(ilist.size());
		}
		
		pointer Data()
		{
			return _storage.IsAllocated() ? _storage.GetAllocatedData() : _storage.GetInplaceData();
		}

		const_pointer Data() const
		{
			return _storage.IsAllocated() ? _storage.GetAllocatedData() : _storage.GetInplaceData();
		}

		reference operator[](size_type index) { ValidateRange(index);  return Data()[index]; }
		const_reference operator[](size_type index) const { ValidateRange(index); return Data()[index]; }

		/// 配列に要素が含まれていない場合、Trueを返します。
		[[nodiscard]] bool IsEmpty() const noexcept { return Size() == 0; }

		/// 配列の要素数を取得します。
		[[nodiscard]] size_type Size() const noexcept { return _storage.GetSize(); }
		[[nodiscard]] std::size_t SizeInBytes() const { return static_cast<std::size_t>(Size()) * sizeof(T); }
		
		/// 再割り当てをせずに配列が保持できる要素の合計を返します。
		[[nodiscard]] size_type Capacity() const noexcept { return _storage.IsAllocated() ? _storage.GetAllocatedCapacity() : _storage.GetInplaceCapacity(); }

		template <class... Args>
		void EmplaceBack(Args&&... args)
		{
			_storage.EmplaceBack(std::forward<Args>(args)...);
		}

	private:
		void ValidateRange(size_type index) const
		{
		}

		Storage_t _storage;
	};

	namespace pmr
	{
		template<typename T, std::int32_t Capacity>
		using InplaceVector = zen::InplaceVector<T, Capacity, std::pmr::polymorphic_allocator<T>>;
	}
}