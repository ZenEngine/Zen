#pragma once
#include <ZnCore/AssertionMacros.h>
#include <ZnCore/Containers/String.h>
#include <ZnCore/Containers/StringView.h>

#include <compare>
#include <cstddef>
#include <iterator>
#include <string>

namespace zen
{
	/**
	* インライン容量Nを持つ所有文字列(=SmallString)。N文字まではヒープを使わず、超えたらヒープへ溢れる。
	*
	* 立ち位置(議論の結論):
	* - 固定SBOの [[TString]] では出せない「**使用箇所ごとに容量Nを選べる**」性質を提供する。
	*   例: パスは TInlineString<char8_t, 260>、短い識別子の組み立ては小さめN、のように上限知識を型に焼ける。
	*   LLVMの SmallString<N> / UEの TStringBuilder<N> と同じ役割。
	* - 主にローカルの組み立て・上限が分かるフィールドに使う。境界では ToString() / ToView() で受け渡す。
	* - インライン時は_dataが自分自身を指す(自己参照)ため **トリビアル再配置ではない**。
	*   再配置されるコンテナに大量格納する用途では TString を使うこと。
	*/
	template<typename CharType, size_t N>
	class TInlineString
	{
		static_assert(N > 0, "TInlineString のインライン容量Nは1以上にしてください(0なら TString を使う)");

	public:
		using ElementType = CharType;
		using value_type = CharType;
		using size_type = size_t;
		using iterator = CharType*;
		using const_iterator = const CharType*;
		using ViewType = TStringView<CharType>;
		using TraitsType = std::char_traits<CharType>;

		static constexpr size_type npos = static_cast<size_type>(-1);
		static constexpr size_type InlineCapacity = N;

		//--- 構築 / 破棄

		TInlineString() noexcept
		{
			_buffer[0] = CharType{};
		}

		TInlineString(const CharType* str) : TInlineString{ ViewType{ str } } {}
		TInlineString(const CharType* str, size_type count) : TInlineString{ ViewType{ str, count } } {}

		TInlineString(ViewType view)
		{
			_buffer[0] = CharType{};
			AssignRange(view.GetData(), view.Len());
		}

		TInlineString(const TInlineString& other)
		{
			_buffer[0] = CharType{};
			AssignRange(other._data, other._size);
		}

		TInlineString(TInlineString&& other) noexcept
		{
			MoveFrom(other);
		}

		~TInlineString()
		{
			Deallocate();
		}

		TInlineString& operator=(const TInlineString& other)
		{
			if (this != &other)
			{
				AssignRange(other._data, other._size);
			}
			return *this;
		}

		TInlineString& operator=(TInlineString&& other) noexcept
		{
			if (this != &other)
			{
				Deallocate();
				MoveFrom(other);
			}
			return *this;
		}

		TInlineString& operator=(ViewType view) { AssignRange(view.GetData(), view.Len()); return *this; }
		TInlineString& operator=(const CharType* str) { return (*this = ViewType{ str }); }

		//--- 容量

		[[nodiscard]] size_type Len() const noexcept { return _size; }
		[[nodiscard]] size_type size() const noexcept { return _size; }
		[[nodiscard]] size_type length() const noexcept { return _size; }
		[[nodiscard]] bool IsEmpty() const noexcept { return _size == 0; }
		[[nodiscard]] size_type Capacity() const noexcept { return _capacity; }
		[[nodiscard]] size_type capacity() const noexcept { return _capacity; }
		/** 現在ヒープへ溢れているか(=インラインに収まっていないか)。 */
		[[nodiscard]] bool IsAllocated() const noexcept { return _data != _buffer; }

		void Reserve(size_type newCapacity)
		{
			if (newCapacity > _capacity)
			{
				Reallocate(newCapacity);
			}
		}

		void Reset() noexcept
		{
			_size = 0;
			_data[0] = CharType{};
		}

		void clear() noexcept { Reset(); }

		//--- 要素アクセス

		[[nodiscard]] const CharType& operator[](size_type index) const { ZEN_ASSERT(index < _size); return _data[index]; }
		[[nodiscard]] CharType& operator[](size_type index) { ZEN_ASSERT(index < _size); return _data[index]; }
		[[nodiscard]] const CharType& Front() const { ZEN_ASSERT(!IsEmpty()); return _data[0]; }
		[[nodiscard]] CharType& Front() { ZEN_ASSERT(!IsEmpty()); return _data[0]; }
		[[nodiscard]] const CharType& Back() const { ZEN_ASSERT(!IsEmpty()); return _data[_size - 1]; }
		[[nodiscard]] CharType& Back() { ZEN_ASSERT(!IsEmpty()); return _data[_size - 1]; }

		[[nodiscard]] const CharType* GetData() const noexcept { return _data; }
		[[nodiscard]] CharType* GetData() noexcept { return _data; }
		[[nodiscard]] const CharType* data() const noexcept { return _data; }
		[[nodiscard]] CharType* data() noexcept { return _data; }
		[[nodiscard]] const CharType* c_str() const noexcept { return _data; }

		//--- イテレータ

		[[nodiscard]] iterator begin() noexcept { return _data; }
		[[nodiscard]] iterator end() noexcept { return _data + _size; }
		[[nodiscard]] const_iterator begin() const noexcept { return _data; }
		[[nodiscard]] const_iterator end() const noexcept { return _data + _size; }
		[[nodiscard]] const_iterator cbegin() const noexcept { return begin(); }
		[[nodiscard]] const_iterator cend() const noexcept { return end(); }

		//--- 変更

		void Append(ViewType view) { AppendRange(view.GetData(), view.Len()); }
		void Append(const CharType* str, size_type count) { AppendRange(str, count); }

		void PushBack(CharType ch)
		{
			EnsureCapacity(_size + 1);
			_data[_size] = ch;
			++_size;
			_data[_size] = CharType{};
		}

		void push_back(CharType ch) { PushBack(ch); }

		TInlineString& operator+=(ViewType view) { Append(view); return *this; }
		TInlineString& operator+=(const CharType* str) { Append(ViewType{ str }); return *this; }
		TInlineString& operator+=(CharType ch) { PushBack(ch); return *this; }

		//--- 変換 / 検索 / 比較(ビューへ委譲)

		[[nodiscard]] ViewType ToView() const noexcept { return ViewType{ _data, _size }; }
		operator ViewType() const noexcept { return ToView(); }

		/** ヒープ所有のTStringへコピーする(境界での受け渡し用)。 */
		[[nodiscard]] TString<CharType> ToString() const { return TString<CharType>{ ToView() }; }

		[[nodiscard]] int Compare(ViewType other) const noexcept { return ToView().Compare(other); }
		[[nodiscard]] bool Equals(ViewType other) const noexcept { return ToView().Equals(other); }
		[[nodiscard]] bool StartsWith(ViewType prefix) const noexcept { return ToView().StartsWith(prefix); }
		[[nodiscard]] bool EndsWith(ViewType suffix) const noexcept { return ToView().EndsWith(suffix); }
		[[nodiscard]] bool Contains(ViewType substr) const noexcept { return ToView().Contains(substr); }
		[[nodiscard]] size_type Find(ViewType needle, size_type startPos = 0) const noexcept { return ToView().Find(needle, startPos); }
		[[nodiscard]] size_type Find(CharType ch, size_type startPos = 0) const noexcept { return ToView().Find(ch, startPos); }

		[[nodiscard]] friend bool operator==(const TInlineString& lhs, ViewType rhs) noexcept { return lhs.ToView().Equals(rhs); }
		[[nodiscard]] friend std::strong_ordering operator<=>(const TInlineString& lhs, ViewType rhs) noexcept { return lhs.ToView() <=> rhs; }

	private:
		void Deallocate() noexcept
		{
			if (IsAllocated())
			{
				delete[] _data;
			}
		}

		/** move元から内容を奪う/コピーする。インライン時はコピー、ヒープ時はポインタを盗む。 */
		void MoveFrom(TInlineString& other) noexcept
		{
			if (other.IsAllocated())
			{
				_data = other._data;
				_size = other._size;
				_capacity = other._capacity;
				// other をインライン空状態へ戻す。
				other._data = other._buffer;
				other._size = 0;
				other._capacity = N;
				other._buffer[0] = CharType{};
			}
			else
			{
				_buffer[0] = CharType{};
				AssignRange(other._buffer, other._size);
			}
		}

		void AssignRange(const CharType* src, size_type count)
		{
			if (count > _capacity)
			{
				Reallocate(count);
			}
			if (count > 0)
			{
				TraitsType::move(_data, src, count);
			}
			_size = count;
			_data[_size] = CharType{};
		}

		void AppendRange(const CharType* src, size_type count)
		{
			if (count == 0)
			{
				return;
			}
			EnsureCapacity(_size + count);
			TraitsType::move(_data + _size, src, count);
			_size += count;
			_data[_size] = CharType{};
		}

		void EnsureCapacity(size_type minCapacity)
		{
			if (minCapacity > _capacity)
			{
				const size_type grown{ _capacity + _capacity / 2 };
				Reallocate(minCapacity > grown ? minCapacity : grown);
			}
		}

		/** newCapacityへ(必ずヒープで)再確保し、内容とnull終端を引き継ぐ。一度溢れたらインラインへは戻さない。 */
		void Reallocate(size_type newCapacity)
		{
			ZEN_ASSERT(newCapacity >= _size);
			CharType* newData{ new CharType[newCapacity + 1] };
			if (_size > 0)
			{
				TraitsType::copy(newData, _data, _size);
			}
			newData[_size] = CharType{};
			Deallocate();
			_data = newData;
			_capacity = newCapacity;
		}

		CharType* _data{ _buffer };
		size_type _size{ 0 };
		size_type _capacity{ N };
		CharType _buffer[N + 1];
	};
}
