#pragma once
#include <ZnCore/AssertionMacros.h>
#include <ZnCore/Containers/StringView.h>
#include <ZnCore/Memory/Allocator.h>

#include <compare>
#include <cstddef>
#include <cstring>
#include <initializer_list>
#include <iterator>
#include <string>
#include <type_traits>
#include <utility>

namespace zen
{
	/**
	* 所有・可変のUTF-8(文字型はテンプレート)文字列。エンジンの「保存される本命」型。
	*
	* 設計方針(議論の結論):
	* - **SBO(Small Buffer Optimization)は持たない。** 常にヒープ(空のときは未確保)。
	*   - moveは「ポインタを盗む」O(1)。SBOのようにインラインバッファをコピーしない。
	*   - 状態は{ポインタ, サイズ, 容量}のみで自己参照を含まないため **トリビアル再配置可能**
	*     (将来の独自Arrayがmemcpyで要素を再配置できる)。UEのFStringと同じ判断。
	* - 小文字列のヒープ回避が要る局面は、容量を使用箇所で選べる [[TInlineString]](=SmallString)や
	*   将来の識別子インターン型(Name)が担当する。Stringにそれらを背負わせない。
	* - APIは [[TStringView]] と同じハイブリッド(PascalCase主 + range-for/ranges用の小文字begin/end等)。
	* - バッファは常にnull終端を維持する(GetData()/c_str()はnull終端を返す)。
	*
	* エンコーディングは型(char8_t等)と不変条件で表す。本クラスはバイト列を保持するだけで検証はしない。
	*/
	template<typename CharType, typename Allocator = HeapAllocator>
	class TString
	{
	public:
		using ElementType = CharType;
		using value_type = CharType;
		using SizeType = size_t;
		using size_type = size_t;
		using pointer = CharType*;
		using const_pointer = const CharType*;
		using reference = CharType&;
		using const_reference = const CharType&;
		using iterator = CharType*;
		using const_iterator = const CharType*;
		using reverse_iterator = std::reverse_iterator<iterator>;
		using const_reverse_iterator = std::reverse_iterator<const_iterator>;

		using ViewType = TStringView<CharType>;
		using TraitsType = std::char_traits<CharType>;

		static constexpr size_type npos = static_cast<size_type>(-1);

		//--- 構築 / 破棄

		TString() noexcept = default;

		/** null終端文字列から構築する。 */
		TString(const CharType* str)
			: TString{ ViewType{ str } }
		{
		}

		/** ポインタと長さから構築する。 */
		TString(const CharType* str, size_type count)
			: TString{ ViewType{ str, count } }
		{
		}

		/** ビューから構築する(TString / std::string / リテラルもここへ暗黙変換される)。 */
		TString(ViewType view)
		{
			AssignRange(view.GetData(), view.Len());
		}

		/** count個のchで構築する。 */
		TString(size_type count, CharType ch)
		{
			if (count > 0)
			{
				Reserve(count);
				TraitsType::assign(_data, count, ch);
				_size = count;
				_data[_size] = CharType{};
			}
		}

		TString(const TString& other)
		{
			AssignRange(other._data, other._size);
		}

		/** moveはポインタを盗むO(1)。 */
		TString(TString&& other) noexcept
			: _data{ other._data }
			, _size{ other._size }
			, _capacity{ other._capacity }
		{
			other._data = nullptr;
			other._size = 0;
			other._capacity = 0;
		}

		~TString()
		{
			Deallocate();
		}

		TString& operator=(const TString& other)
		{
			if (this != &other)
			{
				AssignRange(other._data, other._size);
			}
			return *this;
		}

		TString& operator=(TString&& other) noexcept
		{
			if (this != &other)
			{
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

		TString& operator=(ViewType view)
		{
			AssignRange(view.GetData(), view.Len());
			return *this;
		}

		TString& operator=(const CharType* str)
		{
			return (*this = ViewType{ str });
		}

		//--- 容量

		[[nodiscard]] size_type Len() const noexcept { return _size; }
		[[nodiscard]] size_type size() const noexcept { return _size; }
		[[nodiscard]] size_type length() const noexcept { return _size; }
		[[nodiscard]] bool IsEmpty() const noexcept { return _size == 0; }
		[[nodiscard]] size_type Capacity() const noexcept { return _capacity; }
		[[nodiscard]] size_type capacity() const noexcept { return _capacity; }

		/** 少なくともnewCapacity文字を追加確保なしで保持できるようにする。 */
		void Reserve(size_type newCapacity)
		{
			if (newCapacity > _capacity)
			{
				Reallocate(newCapacity);
			}
		}

		/** 内容を空にする(確保済みバッファは保持する)。 */
		void Reset() noexcept
		{
			_size = 0;
			if (_data)
			{
				_data[0] = CharType{};
			}
		}

		void Empty() noexcept { Reset(); }
		void clear() noexcept { Reset(); }

		//--- 要素アクセス

		[[nodiscard]] const CharType& operator[](size_type index) const
		{
			ZEN_ASSERT(index < _size);
			return _data[index];
		}

		[[nodiscard]] CharType& operator[](size_type index)
		{
			ZEN_ASSERT(index < _size);
			return _data[index];
		}

		[[nodiscard]] const CharType& Front() const { ZEN_ASSERT(!IsEmpty()); return _data[0]; }
		[[nodiscard]] CharType& Front() { ZEN_ASSERT(!IsEmpty()); return _data[0]; }
		[[nodiscard]] const CharType& Back() const { ZEN_ASSERT(!IsEmpty()); return _data[_size - 1]; }
		[[nodiscard]] CharType& Back() { ZEN_ASSERT(!IsEmpty()); return _data[_size - 1]; }

		/** 先頭ポインタ(null終端)。空でも有効なnull終端を返す。 */
		[[nodiscard]] const CharType* GetData() const noexcept { return _data ? _data : EmptyTerminator(); }
		[[nodiscard]] CharType* GetData() noexcept { return _data ? _data : nullptr; }
		[[nodiscard]] const CharType* data() const noexcept { return GetData(); }
		[[nodiscard]] CharType* data() noexcept { return _data; }
		/** C文字列(null終端)。 */
		[[nodiscard]] const CharType* c_str() const noexcept { return _data ? _data : EmptyTerminator(); }

		//--- イテレータ

		[[nodiscard]] iterator begin() noexcept { return _data; }
		[[nodiscard]] iterator end() noexcept { return _data + _size; }
		[[nodiscard]] const_iterator begin() const noexcept { return _data; }
		[[nodiscard]] const_iterator end() const noexcept { return _data + _size; }
		[[nodiscard]] const_iterator cbegin() const noexcept { return begin(); }
		[[nodiscard]] const_iterator cend() const noexcept { return end(); }

		//--- 変更

		void Append(ViewType view)
		{
			AppendRange(view.GetData(), view.Len());
		}

		void Append(const CharType* str, size_type count) { AppendRange(str, count); }

		void PushBack(CharType ch)
		{
			EnsureCapacity(_size + 1);
			_data[_size] = ch;
			++_size;
			_data[_size] = CharType{};
		}

		void push_back(CharType ch) { PushBack(ch); }

		TString& operator+=(ViewType view) { Append(view); return *this; }
		TString& operator+=(const CharType* str) { Append(ViewType{ str }); return *this; }
		TString& operator+=(CharType ch) { PushBack(ch); return *this; }

		//--- 部分文字列(所有コピーを返す。UE: Left/Right/Mid、STL: substr)

		[[nodiscard]] TString Left(size_type count) const { return TString{ ToView().Left(count) }; }
		[[nodiscard]] TString Right(size_type count) const { return TString{ ToView().Right(count) }; }
		[[nodiscard]] TString Mid(size_type position, size_type count = npos) const
		{
			return TString{ ToView().Mid(position, count) };
		}
		[[nodiscard]] TString SubStr(size_type position, size_type count = npos) const
		{
			return TString{ ToView().SubStr(position, count) };
		}

		[[nodiscard]] TString ToLower() const
		{
			TString result{ *this };
			for (CharType& ch : result)
			{
				ch = ToLowerAscii(ch);
			}
			return result;
		}

		//--- 検索 / 比較(ビューへ委譲)

		[[nodiscard]] ViewType ToView() const noexcept { return ViewType{ GetData(), _size }; }
		operator ViewType() const noexcept { return ToView(); }

		[[nodiscard]] int Compare(ViewType other) const noexcept { return ToView().Compare(other); }
		[[nodiscard]] bool Equals(ViewType other) const noexcept { return ToView().Equals(other); }
		[[nodiscard]] bool EqualsIgnoreCase(ViewType other) const noexcept { return ToView().EqualsIgnoreCase(other); }
		[[nodiscard]] bool StartsWith(ViewType prefix) const noexcept { return ToView().StartsWith(prefix); }
		[[nodiscard]] bool StartsWithIgnoreCase(ViewType prefix) const noexcept { return ToView().StartsWithIgnoreCase(prefix); }
		[[nodiscard]] bool EndsWith(ViewType suffix) const noexcept { return ToView().EndsWith(suffix); }
		[[nodiscard]] bool Contains(ViewType substr) const noexcept { return ToView().Contains(substr); }
		[[nodiscard]] size_type Find(ViewType needle, size_type startPos = 0) const noexcept
		{
			return ToView().Find(needle, startPos);
		}
		[[nodiscard]] size_type Find(CharType ch, size_type startPos = 0) const noexcept
		{
			return ToView().Find(ch, startPos);
		}
		[[nodiscard]] size_type RFind(ViewType needle) const noexcept { return ToView().RFind(needle); }
		[[nodiscard]] size_type FindLastOf(ViewType set, size_type startPos = npos) const noexcept { return ToView().FindLastOf(set, startPos); }
		[[nodiscard]] size_type FindLastOf(CharType ch, size_type startPos = npos) const noexcept { return ToView().FindLastOf(ch, startPos); }

		//--- STL互換の小文字エイリアス / メソッド(std::basic_string からの移行を容易にする)

		[[nodiscard]] bool empty() const noexcept { return IsEmpty(); }
		[[nodiscard]] const CharType& front() const { return Front(); }
		[[nodiscard]] CharType& front() { return Front(); }
		[[nodiscard]] const CharType& back() const { return Back(); }
		[[nodiscard]] CharType& back() { return Back(); }

		void append(ViewType view) { Append(view); }
		void append(const CharType* str, size_type count) { AppendRange(str, count); }
		void assign(ViewType view) { AssignRange(view.GetData(), view.Len()); }
		void assign(const CharType* str, size_type count) { AssignRange(str, count); }

		[[nodiscard]] TString substr(size_type position, size_type count = npos) const { return SubStr(position, count); }
		[[nodiscard]] size_type find(ViewType needle, size_type startPos = 0) const noexcept { return Find(needle, startPos); }
		[[nodiscard]] size_type find(CharType ch, size_type startPos = 0) const noexcept { return Find(ch, startPos); }
		[[nodiscard]] size_type rfind(ViewType needle) const noexcept { return RFind(needle); }
		[[nodiscard]] size_type find_last_of(ViewType set, size_type startPos = npos) const noexcept { return FindLastOf(set, startPos); }
		[[nodiscard]] size_type find_last_of(CharType ch, size_type startPos = npos) const noexcept { return FindLastOf(ch, startPos); }
		[[nodiscard]] bool starts_with(ViewType prefix) const noexcept { return StartsWith(prefix); }
		[[nodiscard]] bool ends_with(ViewType suffix) const noexcept { return EndsWith(suffix); }
		[[nodiscard]] int compare(ViewType other) const noexcept { return Compare(other); }
		void reserve(size_type newCapacity) { Reserve(newCapacity); }

		/** std::basic_string::resize相当。拡張分はchで埋める。 */
		void resize(size_type count, CharType ch = CharType{})
		{
			if (count <= _size)
			{
				_size = count;
				if (_data)
				{
					_data[_size] = CharType{};
				}
				return;
			}
			EnsureCapacity(count);
			TraitsType::assign(_data + _size, count - _size, ch);
			_size = count;
			_data[_size] = CharType{};
		}

		/** std::basic_string_view へ暗黙変換(std/サードパーティAPIとの相互運用)。 */
		operator std::basic_string_view<CharType>() const noexcept
		{
			return std::basic_string_view<CharType>{ GetData(), _size };
		}

		//--- 比較演算子(hidden friend。C++20の逆順合成によりview側からの比較も賄える)

		[[nodiscard]] friend bool operator==(const TString& lhs, const TString& rhs) noexcept
		{
			return lhs.ToView().Equals(rhs.ToView());
		}

		[[nodiscard]] friend bool operator==(const TString& lhs, ViewType rhs) noexcept
		{
			return lhs.ToView().Equals(rhs);
		}

		// const CharType*専用。これが無いとリテラル比較が (TString,TString) と (TString,ViewType) の
		// どちらにも1ユーザ変換で当たり曖昧になる。標準変換(配列→ポインタ)で確実にここへ束ねる。
		[[nodiscard]] friend bool operator==(const TString& lhs, const CharType* rhs) noexcept
		{
			return lhs.ToView().Equals(ViewType{ rhs });
		}

		[[nodiscard]] friend std::strong_ordering operator<=>(const TString& lhs, const TString& rhs) noexcept
		{
			return lhs.ToView() <=> rhs.ToView();
		}

		[[nodiscard]] friend std::strong_ordering operator<=>(const TString& lhs, ViewType rhs) noexcept
		{
			return lhs.ToView() <=> rhs;
		}

		[[nodiscard]] friend std::strong_ordering operator<=>(const TString& lhs, const CharType* rhs) noexcept
		{
			return lhs.ToView() <=> ViewType{ rhs };
		}

	private:
		[[nodiscard]] static constexpr CharType ToLowerAscii(CharType ch) noexcept
		{
			return (ch >= static_cast<CharType>('A') && ch <= static_cast<CharType>('Z'))
				? static_cast<CharType>(ch + (static_cast<CharType>('a') - static_cast<CharType>('A')))
				: ch;
		}

		[[nodiscard]] static const CharType* EmptyTerminator() noexcept
		{
			static const CharType terminator{};
			return &terminator;
		}

		void Deallocate() noexcept
		{
			Allocator::Deallocate(_data, alignof(CharType));
			_data = nullptr;
			_size = 0;
			_capacity = 0;
		}

		/** 既存内容を捨てて[src, src+count)で置き換える。 */
		void AssignRange(const CharType* src, size_type count)
		{
			if (count == 0)
			{
				Reset();
				return;
			}
			if (count > _capacity)
			{
				Reallocate(count);
			}
			TraitsType::move(_data, src, count);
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

		/** 容量がminCapacity未満なら、最低でも倍々で成長させて確保する。 */
		void EnsureCapacity(size_type minCapacity)
		{
			if (minCapacity > _capacity)
			{
				const size_type grown{ _capacity + _capacity / 2 };
				Reallocate(minCapacity > grown ? minCapacity : grown);
			}
		}

		/** 容量をnewCapacityに変更し、既存内容とnull終端を引き継ぐ。 */
		void Reallocate(size_type newCapacity)
		{
			ZEN_ASSERT(newCapacity >= _size);
			// 終端用に+1。
			CharType* newData{
				static_cast<CharType*>(
					Allocator::Allocate(
						(newCapacity + 1) * sizeof(CharType),
						alignof(CharType))) };
			if (_size > 0)
			{
				TraitsType::copy(newData, _data, _size);
			}
			newData[_size] = CharType{};
			Allocator::Deallocate(_data, alignof(CharType));
			_data = newData;
			_capacity = newCapacity;
		}

		CharType* _data{ nullptr };
		size_type _size{ 0 };
		size_type _capacity{ 0 };
	};

	//--- 連結(所有Stringを返す)

	// rhsはtype_identityで非推論にする。これによりCharTypeはlhsからのみ推論され、
	// rhsには TString / TStringView / const CharType*(リテラル)など ViewType へ変換可能な
	// あらゆる型を1つのオーバーロードで受けられる(TString + TString も含む)。
	template<typename CharType, typename Allocator>
	[[nodiscard]] TString<CharType, Allocator> operator+(
		TString<CharType, Allocator> lhs,
		std::type_identity_t<TStringView<CharType>> rhs)
	{
		lhs.Append(rhs);
		return lhs;
	}

	template<typename CharType, typename Allocator>
	[[nodiscard]] TString<CharType, Allocator> operator+(
		TString<CharType, Allocator> lhs,
		CharType rhs)
	{
		lhs.PushBack(rhs);
		return lhs;
	}

	//--- 文字型ごとの別名(UE: FAnsiString / FWideString / FUtf8String 相当)。
	// 既存の zen::String(=std::string, Strings/String.h)とは衝突させない。
	using AnsiString = TString<char>;
	using WideString = TString<wchar_t>;
	using Utf8String = TString<char8_t>;
}

//--- 連想コンテナのキー用ハッシュ(対応するビューのハッシュへ委譲)。
template<typename CharType, typename Allocator>
struct std::hash<zen::TString<CharType, Allocator>>
{
	[[nodiscard]] size_t operator()(
		const zen::TString<CharType, Allocator>& str) const noexcept
	{
		return std::hash<zen::TStringView<CharType>>{}(str.ToView());
	}
};
