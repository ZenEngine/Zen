#pragma once
#include <ZnCore/AssertionMacros.h>
#include <ZnCore/Memory/Allocator.h>

#include <concepts>
#include <cstddef>
#include <cstring>
#include <initializer_list>
#include <new>
#include <type_traits>
#include <utility>

namespace zen
{
	/**
	* 動的配列(std::vector 相当)。エンジンの可変長コンテナの本命。
	*
	* - 要素は連続配置。容量は必要に応じて1.5倍成長。非トリビアル型は配置newで構築し、
	*   再確保時はムーブ構築する(トリビアルコピー可能型はmemcpyで高速化)。
	* - **SwapRemove**: 末尾を穴へ移してpopするO(1)削除。順序は壊れる。
	*   順序維持の削除は RemoveAt(O(n)シフト)。
	* - APIは TString 同様のハイブリッド(PascalCase主 + range-for/STL移行用の小文字)。
	* - まだ std::vector の置き換えはしない(並立追加)。
	*/
	template<typename T, typename Allocator = HeapAllocator>
	class TArray final
	{
	public:
		using ElementType = T;
		using value_type = T;
		using SizeType = size_t;
		using size_type = size_t;
		using iterator = T*;
		using const_iterator = const T*;

		static constexpr SizeType npos = static_cast<SizeType>(-1);

		//--- 構築 / 破棄

		TArray() noexcept = default;

		/** count個をデフォルト構築する。 */
		explicit TArray(SizeType count)
		{
			Reserve(count);
			for (SizeType i{ 0 }; i < count; ++i)
			{
				::new (static_cast<void*>(_data + i)) T();
			}
			_size = count;
		}

		/** count個をvalueのコピーで埋める。 */
		TArray(SizeType count, const T& value)
		{
			Reserve(count);
			for (SizeType i{ 0 }; i < count; ++i)
			{
				::new (static_cast<void*>(_data + i)) T(value);
			}
			_size = count;
		}

		TArray(std::initializer_list<T> init)
		{
			Reserve(init.size());
			for (const T& value : init)
			{
				::new (static_cast<void*>(_data + _size)) T(value);
				++_size;
			}
		}

		/** [first, first+count) からコピー構築する。 */
		TArray(const T* first, SizeType count)
		{
			Reserve(count);
			for (SizeType i{ 0 }; i < count; ++i)
			{
				::new (static_cast<void*>(_data + i)) T(first[i]);
			}
			_size = count;
		}

		TArray(const TArray& other)
		{
			Reserve(other._size);
			for (SizeType i{ 0 }; i < other._size; ++i)
			{
				::new (static_cast<void*>(_data + i)) T(other._data[i]);
			}
			_size = other._size;
		}

		TArray(TArray&& other) noexcept
			: _data{ other._data }
			, _size{ other._size }
			, _capacity{ other._capacity }
		{
			other._data = nullptr;
			other._size = 0;
			other._capacity = 0;
		}

		~TArray()
		{
			DestroyElements();
			Deallocate();
		}

		TArray& operator=(const TArray& other)
		{
			if (this != &other)
			{
				DestroyElements();
				if (other._size > _capacity)
				{
					Deallocate();
					Allocate(other._size);
				}
				for (SizeType i{ 0 }; i < other._size; ++i)
				{
					::new (static_cast<void*>(_data + i)) T(other._data[i]);
				}
				_size = other._size;
			}
			return *this;
		}

		TArray& operator=(TArray&& other) noexcept
		{
			if (this != &other)
			{
				DestroyElements();
				Deallocate();
				_data = other._data;
				_size = other._size;
				_capacity = other._capacity;
				other._data = nullptr;
				other._size = 0;
				other._capacity = 0;
			}
			return *this;
		}

		//--- 容量

		[[nodiscard]] SizeType Num() const noexcept { return _size; }
		[[nodiscard]] SizeType size() const noexcept { return _size; }
		[[nodiscard]] bool IsEmpty() const noexcept { return _size == 0; }
		[[nodiscard]] bool empty() const noexcept { return _size == 0; }
		[[nodiscard]] SizeType Capacity() const noexcept { return _capacity; }
		[[nodiscard]] SizeType capacity() const noexcept { return _capacity; }
		[[nodiscard]] bool IsValidIndex(SizeType index) const noexcept { return index < _size; }

		void Reserve(SizeType newCapacity)
		{
			if (newCapacity > _capacity)
			{
				Reallocate(newCapacity);
			}
		}

		/** サイズをcountに合わせる(増分はデフォルト構築、減分は末尾を破棄)。 */
		void Resize(SizeType count)
		{
			if (count < _size)
			{
				for (SizeType i{ count }; i < _size; ++i)
				{
					_data[i].~T();
				}
				_size = count;
			}
			else if (count > _size)
			{
				Reserve(count);
				for (SizeType i{ _size }; i < count; ++i)
				{
					::new (static_cast<void*>(_data + i)) T();
				}
				_size = count;
			}
		}

		/** 要素を全破棄する(容量は保持)。 */
		void Reset() noexcept
		{
			DestroyElements();
			_size = 0;
		}

		void clear() noexcept { Reset(); }

		/** 容量をサイズまで切り詰める。 */
		void Shrink()
		{
			if (_capacity > _size)
			{
				Reallocate(_size);
			}
		}

		//--- 要素アクセス

		[[nodiscard]] T& operator[](SizeType index)
		{
			ZEN_ASSERT(index < _size);
			return _data[index];
		}
		[[nodiscard]] const T& operator[](SizeType index) const
		{
			ZEN_ASSERT(index < _size);
			return _data[index];
		}

		[[nodiscard]] T& Front() { ZEN_ASSERT(!IsEmpty()); return _data[0]; }
		[[nodiscard]] const T& Front() const { ZEN_ASSERT(!IsEmpty()); return _data[0]; }
		[[nodiscard]] T& Back() { ZEN_ASSERT(!IsEmpty()); return _data[_size - 1]; }
		[[nodiscard]] const T& Back() const { ZEN_ASSERT(!IsEmpty()); return _data[_size - 1]; }

		[[nodiscard]] T* GetData() noexcept { return _data; }
		[[nodiscard]] const T* GetData() const noexcept { return _data; }
		[[nodiscard]] T* data() noexcept { return _data; }
		[[nodiscard]] const T* data() const noexcept { return _data; }

		//--- イテレータ

		[[nodiscard]] iterator begin() noexcept { return _data; }
		[[nodiscard]] iterator end() noexcept { return _data + _size; }
		[[nodiscard]] const_iterator begin() const noexcept { return _data; }
		[[nodiscard]] const_iterator end() const noexcept { return _data + _size; }
		[[nodiscard]] const_iterator cbegin() const noexcept { return _data; }
		[[nodiscard]] const_iterator cend() const noexcept { return _data + _size; }

		//--- 追加(Add/Emplaceは追加した要素のインデックスを返す)

		SizeType Add(const T& value)
		{
			EnsureCapacity(_size + 1);
			::new (static_cast<void*>(_data + _size)) T(value);
			return _size++;
		}

		SizeType Add(T&& value)
		{
			EnsureCapacity(_size + 1);
			::new (static_cast<void*>(_data + _size)) T(std::move(value));
			return _size++;
		}

		SizeType AddUninitialized()
		{
			return AddUninitialized(1);
		}

		/*
		 * 高速化用の低レベルAPI。
		 *
		 * 生メモリを確保して Num() だけを増やし、要素のコンストラクタは呼ばない。
		 * 非trivial型で使う場合は、返されたスロットを読む・破棄する・コピーする・
		 * ムーブする・再確保する・Resetする前に、呼び出し側が必ず placement new などで
		 * 全スロットを構築すること。
		 *
		 * Num() の範囲内に未構築の非trivial要素を残すと未定義動作になる。
		 * 意図的に生スロットが必要な場合以外は Add/Emplace/Resize を使うこと。
		 */
		SizeType AddUninitialized(SizeType count)
		{
			const SizeType index{ _size };
			EnsureCapacity(_size + count);
			_size += count;
			return index;
		}

		SizeType AddUnique(ElementType&& item)
		{
			const SizeType existingIndex{ IndexOf(item) };
			if (existingIndex != npos)
			{
				return existingIndex;
			}
			return Add(std::move(item));
		}

		template<typename... Args>
		T& Emplace(Args&&... args)
		{
			EnsureCapacity(_size + 1);
			T* element{ ::new (static_cast<void*>(_data + _size)) T(std::forward<Args>(args)...) };
			++_size;
			return *element;
		}

		// STL互換
		void push_back(const T& value) { Add(value); }
		void push_back(T&& value) { Add(std::move(value)); }
		template<typename... Args>
		T& emplace_back(Args&&... args) { return Emplace(std::forward<Args>(args)...); }

		void Append(const T* first, SizeType count)
		{
			EnsureCapacity(_size + count);
			for (SizeType i{ 0 }; i < count; ++i)
			{
				::new (static_cast<void*>(_data + _size + i)) T(first[i]);
			}
			_size += count;
		}

		void Append(const TArray& other) { Append(other._data, other._size); }
		void Append(std::initializer_list<T> init) { Append(init.begin(), init.size()); }

		/** indexの位置にvalueを挿入する(以降を後ろへシフト。O(n))。 */
		void Insert(SizeType index, const T& value)
		{
			ZEN_ASSERT(index <= _size);
			EnsureCapacity(_size + 1);
			// 末尾を1つ後ろへムーブ構築してから、後方からシフトする。
			if (index == _size)
			{
				::new (static_cast<void*>(_data + _size)) T(value);
			}
			else
			{
				::new (static_cast<void*>(_data + _size)) T(std::move(_data[_size - 1]));
				for (SizeType i{ _size - 1 }; i > index; --i)
				{
					_data[i] = std::move(_data[i - 1]);
				}
				_data[index] = value;
			}
			++_size;
		}

		/** indexの位置にvalueをムーブ挿入する(move-only 型用)。 */
		void Insert(SizeType index, T&& value)
		{
			ZEN_ASSERT(index <= _size);
			EnsureCapacity(_size + 1);
			if (index == _size)
			{
				::new (static_cast<void*>(_data + _size)) T(std::move(value));
			}
			else
			{
				::new (static_cast<void*>(_data + _size)) T(std::move(_data[_size - 1]));
				for (SizeType i{ _size - 1 }; i > index; --i)
				{
					_data[i] = std::move(_data[i - 1]);
				}
				_data[index] = std::move(value);
			}
			++_size;
		}

		//--- 削除

		/** 順序を保って削除(以降を前へシフト。O(n))。 */
		void RemoveAt(SizeType index)
		{
			ZEN_ASSERT(index < _size);
			for (SizeType i{ index }; i + 1 < _size; ++i)
			{
				_data[i] = std::move(_data[i + 1]);
			}
			_data[_size - 1].~T();
			--_size;
		}

		/**
		* 末尾要素を穴へ移して削除(O(1))。**順序は保たれない**。ホットパスでの除去に使う。
		*/
		void SwapRemove(SizeType index)
		{
			ZEN_ASSERT(index < _size);
			if (index != _size - 1)
			{
				_data[index] = std::move(_data[_size - 1]);
			}
			_data[_size - 1].~T();
			--_size;
		}

		/** 末尾を取り出して返す。 */
		T Pop()
		{
			ZEN_ASSERT(!IsEmpty());
			T result{ std::move(_data[_size - 1]) };
			_data[_size - 1].~T();
			--_size;
			return result;
		}

		void pop_back()
		{
			ZEN_ASSERT(!IsEmpty());
			_data[_size - 1].~T();
			--_size;
		}

		//--- 検索

		[[nodiscard]] SizeType IndexOf(const T& value) const
		{
			for (SizeType i{ 0 }; i < _size; ++i)
			{
				if (_data[i] == value)
				{
					return i;
				}
			}
			return npos;
		}

		[[nodiscard]] bool Contains(const T& value) const { return IndexOf(value) != npos; }

		// 述語は「const T& を受けて bool を返す呼び出し可能物」に限定する(std::predicate)。
		// 未制約テンプレートより意図が明確で、誤用時のエラーも分かりやすくなる。

		/** Pred を満たす要素だけを集めた新しい配列を返す。 */
		template<typename Predicate>
			requires std::predicate<Predicate, const T&>
		[[nodiscard]] TArray FilterByPredicate(Predicate pred) const
		{
			TArray result{};
			for (SizeType i{ 0 }; i < _size; ++i)
			{
				if (pred(_data[i]))
				{
					result.Add(_data[i]);
				}
			}
			return result;
		}

		/** Pred を最初に満たす要素へのポインタを返す。無ければ nullptr。 */
		template<typename Predicate>
			requires std::predicate<Predicate, const T&>
		[[nodiscard]] T* FindByPredicate(Predicate pred)
		{
			for (SizeType i{ 0 }; i < _size; ++i)
			{
				if (pred(_data[i]))
				{
					return &_data[i];
				}
			}
			return nullptr;
		}

		template<typename Predicate>
			requires std::predicate<Predicate, const T&>
		[[nodiscard]] const T* FindByPredicate(Predicate pred) const
		{
			for (SizeType i{ 0 }; i < _size; ++i)
			{
				if (pred(_data[i]))
				{
					return &_data[i];
				}
			}
			return nullptr;
		}

		//--- 比較

		[[nodiscard]] friend bool operator==(const TArray& lhs, const TArray& rhs)
		{
			if (lhs._size != rhs._size)
			{
				return false;
			}
			for (SizeType i{ 0 }; i < lhs._size; ++i)
			{
				if (!(lhs._data[i] == rhs._data[i]))
				{
					return false;
				}
			}
			return true;
		}

	private:
		void Allocate(SizeType capacity)
		{
			_data = static_cast<T*>(Allocator::Allocate(capacity * sizeof(T), alignof(T)));
			_capacity = capacity;
		}

		void Deallocate() noexcept
		{
			if (_data)
			{
				Allocator::Deallocate(_data, alignof(T));
				_data = nullptr;
				_capacity = 0;
			}
		}

		void DestroyElements() noexcept
		{
			if constexpr (!std::is_trivially_destructible_v<T>)
			{
				for (SizeType i{ 0 }; i < _size; ++i)
				{
					_data[i].~T();
				}
			}
		}

		void EnsureCapacity(SizeType minCapacity)
		{
			if (minCapacity > _capacity)
			{
				const SizeType grown{ _capacity + _capacity / 2 };
				Reallocate(minCapacity > grown ? minCapacity : grown);
			}
		}

		/** newCapacityへ再確保し、既存要素を新バッファへ移送する。 */
		void Reallocate(SizeType newCapacity)
		{
			ZEN_ASSERT(newCapacity >= _size);
			T* newData{
				static_cast<T*>(Allocator::Allocate(newCapacity * sizeof(T), alignof(T))) };
			if constexpr (std::is_trivially_copyable_v<T>)
			{
				if (_size > 0)
				{
					std::memcpy(newData, _data, _size * sizeof(T));
				}
			}
			else
			{
				for (SizeType i{ 0 }; i < _size; ++i)
				{
					::new (static_cast<void*>(newData + i)) T(std::move(_data[i]));
					_data[i].~T();
				}
			}
			Deallocate();
			_data = newData;
			_capacity = newCapacity;
		}

		T* _data{ nullptr };
		SizeType _size{ 0 };
		SizeType _capacity{ 0 };
	};
}
