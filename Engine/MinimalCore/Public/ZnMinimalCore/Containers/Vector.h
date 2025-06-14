#pragma once
#include <ZnMinimalCore/AssertionMacros.h>
#include <memory>
#include <cstdint>
#include <initializer_list>
#include <utility>
#include <optional>

namespace zen
{
	inline constexpr int32_t IndexNone = -1;

	template<typename ContainerType, typename ValueType, typename SizeType>
	struct TIndexingIterator
	{
	public:
		using difference_type = SizeType;
		using iterator_category = std::random_access_iterator_tag;

		TIndexingIterator(ContainerType& container, SizeType index)
			: _container{ container }
			, _index{ index }
		{
		}

		TIndexingIterator& operator++()
		{
			++_index;
			return *this;
		}

		TIndexingIterator operator++(int) {
			TIndexingIterator tmp = *this;
			++_index;
			return tmp;
		}

		TIndexingIterator& operator--()
		{
			--_index;
			return *this;
		}

		TIndexingIterator operator--(int) {
			TIndexingIterator tmp = *this;
			--_index;
			return tmp;
		}

		TIndexingIterator& operator+=(difference_type n) { _index += n; return *this; }
		TIndexingIterator& operator-=(difference_type n) { _index -= n; return *this; }
		//TIndexingIterator operator+(difference_type n) const { return TIndexingIterator(_index + n); }
		//TIndexingIterator operator-(difference_type n) const { return TIndexingIterator(_index - n); }
		//difference_type operator-(const TIndexingIterator& rhs) const { return static_cast<difference_type>(_index) - static_cast<difference_type>(rhs._index); }

	private:
		// operator->のために必要。
		ContainerType& _container;
		SizeType _index;
	};

	template<typename T>
	struct TReversePointerIterator
	{
		constexpr explicit TReversePointerIterator(T* ptr)
			: _ptr(ptr)
		{
		}

		constexpr T& operator*() const
		{
			return *(_ptr - 1);
		}

		constexpr TReversePointerIterator& operator++()
		{
			--_ptr;
			return *this;
		}

		constexpr bool operator!=(const TReversePointerIterator& rhs) const
		{
			return _ptr != rhs._ptr;
		}

	private:
		T* _ptr;
	};

	template <class ForwardIterator, class Size, class T>
	ForwardIterator
		uninitialized_fill_or_copy_n(ForwardIterator first,
			Size n,
			const T& x)
	{
		if constexpr (std::
			is_trivially_copyable_v<T>)
		{
			std::uninitialized_fill_n(first, n, x);
		}
		else
		{
			std::uninitialized_copy_n(first, n, x);
		}
	}

	template<typename T, typename Allocator = std::allocator<T>>
	class TVector
	{
	public:
		using value_type = T;
		using reference = T&;
		using const_reference = const T&;
		using allocator_type = Allocator;
		using iterator = T*;
		using const_iterator = const T*;
		using ReverseIterator = TReversePointerIterator<value_type>;
		using ConstReverseIterator = TReversePointerIterator<const value_type>;
		using pointer = typename std::allocator_traits<Allocator>::pointer;
		using const_pointer = typename std::allocator_traits<Allocator>::const_pointer;
		using size_type = int32_t;
		using usize_type = std::make_unsigned_t<size_type>;

		[[nodiscard]] TVector()
			: _allocator{ Allocator() }
			, _size{ 0 }
			, _capacity{ 0 }
		{
		}

		[[nodiscard]] TVector(std::initializer_list<T> ilist)
		{
			_begin = _allocator.allocate(ilist.size());

			// STLの既定にはないが、ほとんどのライブラリで、bitcopy_constructibleによる最適化が行われている。
			// このため、コンストラクタが不要なものは、memcpyで実行される。
			std::uninitialized_copy_n(ilist.begin(), ilist.size(), _begin);
			_capacity = _size = ilist.size();
		}


		~TVector()
		{
			if (_begin)
			{
				if constexpr (!std::is_trivially_destructible_v<T>)
				{
					// 生配列は降順であるが、通常のコンテナクラスではデストラクタの順序は既定されていない。
					std::destroy_n(_begin, _size);
				}

				_allocator.deallocate(_begin, _capacity);
			}
		}

		reference operator[](size_type index) { ValidateRange(index);  return Data()[index]; }
		const_reference operator[](size_type index) const { ValidateRange(index); return Data()[index]; }

		iterator begin() noexcept { return Data(); }
		const_iterator begin() const noexcept { return Data(); }
		iterator end() noexcept { return Data() + Size(); }
		const_iterator end() const noexcept { return Data() + Size(); }
		const_iterator cbegin() const noexcept { return Data(); }
		const_iterator cend() const noexcept { return Data() + Size(); }
		ReverseIterator rbegin() noexcept { return ReverseIterator{ Data() + Size() }; }
		ConstReverseIterator rbegin() const noexcept { return ConstReverseIterator{ Data() + Size() }; }
		ReverseIterator rend() noexcept { return ReverseIterator{ Data() }; }
		ConstReverseIterator rend() const noexcept { return ConstReverseIterator{ Data() }; }

		/**
		* 配列をクリアしてすべての値を削除します。
		* この関数は、Capacityには影響しないことに注意してください。
		*/
		void Clear();
		void Reserve(size_type n);
		void Resize(size_type n);

		[[nodiscard]] pointer Data() noexcept { return _begin; }
		[[nodiscard]] const_pointer Data() const noexcept { return _begin; }

		[[nodiscard]] bool IsValidIndex(size_type index) const { return index >= 0 && index < _size; }

		/** 配列に要素が含まれていない場合、Trueを返します。 */
		[[nodiscard]] bool IsEmpty() const noexcept { return _size == 0; }

		/// 配列の要素数を取得します。
		[[nodiscard]] size_type Size() const noexcept { return _size; }
		
		[[nodiscard]] std::size_t SizeInBytes() const { return static_cast<std::size_t>(_size) * sizeof(T); }

		/// 再割り当てをせずに配列が保持できる要素の合計を返します。
		[[nodiscard]] size_type Capacity() const noexcept { return _capacity; }
	
		template<typename U>
		[[nodiscard]] bool Contains(const U& other) const;

		/// 最初に見つかった同じ要素のインデックスを取得します。
		/// 要素が存在しない場合、IndexNoneを返します。
		[[nodiscard]] size_type IndexOf(const T& item) const;

		template <typename Predicate>
		pointer Find(Predicate match);

		template <typename Predicate>
		const_pointer Find(Predicate match) const;

		std::optional<reference> Last();
		std::optional<const_reference> Last() const;

		template <class... Args>
		reference EmplaceBack(Args&&... args);

		void PushBackUninitialized();

		/**
		* 末尾要素への参照を取得します。
		* @pre 配列が空ではない
		*/
		reference Back();
		const_reference Back() const;


	private:
		size_type ComputeNewCapacity(size_type currentCapacity) const;
		void ValidateRange(size_type index) const;

		[[no_unique_address]] Allocator _allocator;
		pointer _begin{ nullptr };
		size_type _size{};
		size_type _capacity{};
	};


	template<typename T, typename Allocator>
	inline void TVector<T, Allocator>::Clear()
	{
		if (_begin)
		{
			std::destroy_n(_begin, _size);
		}
		_size = 0;
	}

	template<typename T, typename Allocator>
	inline void TVector<T, Allocator>::Reserve(size_type n)
	{
		if (n > Capacity())
		{
			pointer newBegin{ std::allocator_traits<Allocator>::allocate(_allocator, n) };
			std::uninitialized_move_n(_begin, _size, newBegin);
			std::destroy_n(_begin, _size);
			_allocator.deallocate(_begin, _capacity);

			_begin = newBegin;
			_capacity = n;
		}
	}

	template<typename T, typename Allocator>
	inline void TVector<T, Allocator>::Resize(size_type n)
	{
		if (Size() < n)
		{
			const size_type numDiff{ n - Size() };

			pointer newBegin{ std::allocator_traits<Allocator>::allocate(_allocator, n) };
			std::uninitialized_move_n(_begin, _size, newBegin);
			std::uninitialized_fill_n(newBegin, n, T{});
			std::destroy_n(_begin, _size);
			_allocator.deallocate(_begin, _capacity);
			_begin = newBegin;
			_size = n;
		}
		else if (n < 0)
		{
			// @TODO
		}
		else if (n < Size())
		{
			std::destroy(_begin + n, end());
			_size = n;
		}
	}

	template<typename T, typename Allocator>
	inline TVector<T, Allocator>::size_type TVector<T, Allocator>::IndexOf(const T& item) const
	{
		for (const T* data = Data(), *end = _begin + _size; data != end; ++data)
		{
			if (*data == item)
			{
				return size_type{ data - Data() };
			}
		}
		return IndexNone;
	}

	template<typename T, typename Allocator>
	inline std::optional<typename TVector<T, Allocator>::reference> TVector<T, Allocator>::Last()
	{
		if (IsEmpty()) [[unlikely]]
		{
			return std::nullopt;
		}
		return Back();
	}

	template<typename T, typename Allocator>
	inline std::optional<typename TVector<T, Allocator>::const_reference> TVector<T, Allocator>::Last() const
	{
		if (IsEmpty()) [[unlikely]]
		{
			return std::nullopt;
		}
		return Back();
	}

	template<typename T, typename Allocator>
	inline void TVector<T, Allocator>::PushBackUninitialized()
	{
	}

	template<typename T, typename Allocator>
	inline TVector<T, Allocator>::reference TVector<T, Allocator>::Back()
	{
		return Data()[_size - 1];
	}

	template<typename T, typename Allocator>
	inline TVector<T, Allocator>::const_reference TVector<T, Allocator>::Back() const
	{
		return Data()[_size - 1];
	}

	template<typename T, typename Allocator>
	inline TVector<T, Allocator>::size_type TVector<T, Allocator>::ComputeNewCapacity(size_type currentCapacity) const
	{
		return (currentCapacity > 0) ? (2 * currentCapacity) : 1;
	}

	template<typename T, typename Allocator>
	inline void TVector<T, Allocator>::ValidateRange(size_type index) const
	{
		// @TODO
		//ZEN_ASSERT(index >= 0);
	}

	template<typename T, typename Allocator>
	template<typename U>
	inline bool TVector<T, Allocator>::Contains(const U& other) const
	{
		for (const T* data = Data(), *end = _begin + _size; data != end; ++data)
		{
			if (*data == other)
			{
				return true;
			}
		}
		return false;
	}

	template<typename T, typename Allocator>
	template<typename Predicate>
	inline TVector<T, Allocator>::pointer TVector<T, Allocator>::Find(Predicate match)
	{
		for (const T* data = Data(), *end = _begin + _size; data != end; ++data)
		{
			if (match(*data))
			{
				return data;
			}
		}

		return nullptr;
	}

	template<typename T, typename Allocator>
	template<typename Predicate>
	inline TVector<T, Allocator>::const_pointer TVector<T, Allocator>::Find(Predicate match) const
	{
		for (const T* data = Data(), *end = _begin + _size; data != end; ++data)
		{
			if (match(*data))
			{
				return data;
			}
		}

		return nullptr;
	}

	template<typename T, typename Allocator>
	template<class ...Args>
	inline TVector<T, Allocator>::reference TVector<T, Allocator>::EmplaceBack(Args && ...args)
	{
		if (_size < _capacity)
		{
			std::construct_at(_begin + _size, std::forward<Args>(args)...);
			++_size;
		}
		else
		{
			const size_type newCapacity{ ComputeNewCapacity(_capacity) };
			pointer newBegin{ std::allocator_traits<Allocator>::allocate(_allocator, newCapacity) };
			std::uninitialized_move_n(_begin, _size, newBegin);
			std::construct_at(newBegin + _size, std::forward<Args>(args)...);
			std::destroy_n(_begin, _size);
			std::allocator_traits<Allocator>::deallocate(_allocator, _begin, _capacity);
			_begin = newBegin;
			++_size;
			_capacity = newCapacity;
		}
		// Lastを呼ばず、直接呼び出す。これはIsEmptyがfalseであることが確定しているため。
		return Back();
	}
}