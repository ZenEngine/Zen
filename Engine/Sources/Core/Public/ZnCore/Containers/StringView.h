#pragma once
#include <ZnCore/AssertionMacros.h>

#include <compare>
#include <cstddef>
#include <iterator>
#include <string>
#include <string_view>

namespace zen
{
	/**
	* 非所有の文字列ビュー(連続したCharType列へのポインタ+長さ)。
	*
	* 文字型をテンプレートで受け取る(char / wchar_t / char8_t / char16_t / char32_t)。
	* APIはUE(FStringView)とSTL(std::basic_string_view)を参考にしたハイブリッド:
	* - 主要APIはZen/UE流のPascalCase(IsEmpty / Len / GetData / Left / Mid / StartsWith ...)。
	* - range-based forとstd::ranges/汎用コードのために小文字のbegin()/end()/size()/data()も提供する
	*   (UEもranged-for用にbegin/endだけ小文字で出している)。
	* - empty()は提供しない(IsEmpty()を使うこと)。
	*
	* ビューは対象の寿命を所有しない。ダングリングに注意(std::basic_string_viewと同じ契約)。
	*/
	template<typename CharType>
	class TStringView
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
		using const_iterator = const CharType*;
		using iterator = const_iterator;
		using const_reverse_iterator = std::reverse_iterator<const_iterator>;
		using reverse_iterator = const_reverse_iterator;

		using TraitsType = std::char_traits<CharType>;

		/** 見つからなかったことを表す番兵。 */
		static constexpr size_type npos = static_cast<size_type>(-1);

		//--- 構築

		constexpr TStringView() noexcept = default;

		/** null終端文字列から構築する。 */
		constexpr TStringView(const CharType* str)
			: _data{ str }
			, _size{ str ? TraitsType::length(str) : 0 }
		{
		}

		/** ポインタと長さから構築する。 */
		constexpr TStringView(const CharType* str, size_type count)
			: _data{ str }
			, _size{ count }
		{
		}

		/** [first, last) のイテレータ範囲から構築する。 */
		constexpr TStringView(const CharType* first, const CharType* last)
			: _data{ first }
			, _size{ static_cast<size_type>(last - first) }
		{
		}

		/** std::basic_string_viewからの相互運用。 */
		template<typename Traits>
		constexpr TStringView(std::basic_string_view<CharType, Traits> view) noexcept
			: _data{ view.data() }
			, _size{ view.size() }
		{
		}

		/** std::basic_stringからの相互運用。 */
		template<typename Traits, typename Alloc>
		TStringView(const std::basic_string<CharType, Traits, Alloc>& str) noexcept
			: _data{ str.data() }
			, _size{ str.size() }
		{
		}

		/** nullptrからの構築は禁止(長さ計算がUBになるため)。 */
		TStringView(std::nullptr_t) = delete;

		constexpr TStringView(const TStringView&) noexcept = default;
		constexpr TStringView& operator=(const TStringView&) noexcept = default;

		/** std::basic_string_viewへ戻す(既存のstd APIとの相互運用)。 */
		constexpr operator std::basic_string_view<CharType>() const noexcept
		{
			return std::basic_string_view<CharType>{ _data, _size };
		}

		//--- イテレータ(range-based for / std::ranges 用に小文字)

		[[nodiscard]] constexpr const_iterator begin() const noexcept { return _data; }
		[[nodiscard]] constexpr const_iterator end() const noexcept { return _data + _size; }
		[[nodiscard]] constexpr const_iterator cbegin() const noexcept { return begin(); }
		[[nodiscard]] constexpr const_iterator cend() const noexcept { return end(); }
		[[nodiscard]] constexpr const_reverse_iterator rbegin() const noexcept { return const_reverse_iterator{ end() }; }
		[[nodiscard]] constexpr const_reverse_iterator rend() const noexcept { return const_reverse_iterator{ begin() }; }
		[[nodiscard]] constexpr const_reverse_iterator crbegin() const noexcept { return rbegin(); }
		[[nodiscard]] constexpr const_reverse_iterator crend() const noexcept { return rend(); }

		//--- 容量

		/** 文字数(UE: Len)。 */
		[[nodiscard]] constexpr size_type Len() const noexcept { return _size; }
		/** 文字数(STL互換)。 */
		[[nodiscard]] constexpr size_type size() const noexcept { return _size; }
		[[nodiscard]] constexpr size_type length() const noexcept { return _size; }
		/** 空かどうか(empty()は提供しない)。 */
		[[nodiscard]] constexpr bool IsEmpty() const noexcept { return _size == 0; }

		//--- 要素アクセス

		[[nodiscard]] constexpr const CharType& operator[](size_type index) const
		{
			ZEN_ASSERT(index < _size);
			return _data[index];
		}

		[[nodiscard]] constexpr const CharType& Front() const
		{
			ZEN_ASSERT(!IsEmpty());
			return _data[0];
		}

		[[nodiscard]] constexpr const CharType& Back() const
		{
			ZEN_ASSERT(!IsEmpty());
			return _data[_size - 1];
		}

		/** 先頭ポインタ(UE: GetData)。終端はnull終端とは限らない。 */
		[[nodiscard]] constexpr const CharType* GetData() const noexcept { return _data; }
		/** 先頭ポインタ(STL互換)。 */
		[[nodiscard]] constexpr const CharType* data() const noexcept { return _data; }

		//--- 先頭/末尾の削り取り(自身を変更する。std: remove_prefix/suffix、UE: RemovePrefix/Suffix)

		constexpr void RemovePrefix(size_type count)
		{
			ZEN_ASSERT(count <= _size);
			_data += count;
			_size -= count;
		}

		constexpr void RemoveSuffix(size_type count)
		{
			ZEN_ASSERT(count <= _size);
			_size -= count;
		}

		//--- 部分ビュー(新しいビューを返す。UE: Left/Right/Mid、STL: substr)

		/** 先頭からcount文字。countが長さを超えたら全体。 */
		[[nodiscard]] constexpr TStringView Left(size_type count) const noexcept
		{
			return TStringView{ _data, count < _size ? count : _size };
		}

		/** 末尾からcount文字。countが長さを超えたら全体。 */
		[[nodiscard]] constexpr TStringView Right(size_type count) const noexcept
		{
			return count < _size ? TStringView{ _data + (_size - count), count } : *this;
		}

		/** position位置からcount文字。範囲外はクランプする(UE: Mid)。 */
		[[nodiscard]] constexpr TStringView Mid(size_type position, size_type count = npos) const noexcept
		{
			if (position > _size)
			{
				position = _size;
			}
			const size_type remaining{ _size - position };
			return TStringView{ _data + position, count < remaining ? count : remaining };
		}

		/** position位置からcount文字(STL: substr相当。posは範囲内であること)。 */
		[[nodiscard]] constexpr TStringView SubStr(size_type position, size_type count = npos) const
		{
			ZEN_ASSERT(position <= _size);
			const size_type remaining{ _size - position };
			return TStringView{ _data + position, count < remaining ? count : remaining };
		}

		//--- 比較

		/** STL: compare相当。a<b<0, a==b==0, a>b>0。 */
		[[nodiscard]] constexpr int Compare(TStringView other) const noexcept
		{
			const size_type rlen{ _size < other._size ? _size : other._size };
			const int result{ rlen == 0 ? 0 : TraitsType::compare(_data, other._data, rlen) };
			if (result != 0)
			{
				return result;
			}
			if (_size < other._size) { return -1; }
			if (_size > other._size) { return 1; }
			return 0;
		}

		/** 完全一致(大文字小文字を区別)。 */
		[[nodiscard]] constexpr bool Equals(TStringView other) const noexcept
		{
			return _size == other._size
				&& (_size == 0 || TraitsType::compare(_data, other._data, _size) == 0);
		}

		[[nodiscard]] constexpr bool EqualsIgnoreCase(TStringView other) const noexcept
		{
			if (_size != other._size)
			{
				return false;
			}
			for (size_type i{ 0 }; i < _size; ++i)
			{
				if (!TraitsType::eq(ToLowerAscii(_data[i]), ToLowerAscii(other._data[i])))
				{
					return false;
				}
			}
			return true;
		}

		//--- 検索

		[[nodiscard]] constexpr bool StartsWith(TStringView prefix) const noexcept
		{
			return _size >= prefix._size
				&& (prefix._size == 0 || TraitsType::compare(_data, prefix._data, prefix._size) == 0);
		}

		[[nodiscard]] constexpr bool StartsWithIgnoreCase(TStringView prefix) const noexcept
		{
			return _size >= prefix._size && Left(prefix._size).EqualsIgnoreCase(prefix);
		}

		[[nodiscard]] constexpr bool StartsWith(CharType ch) const noexcept
		{
			return !IsEmpty() && TraitsType::eq(_data[0], ch);
		}

		[[nodiscard]] constexpr bool EndsWith(TStringView suffix) const noexcept
		{
			return _size >= suffix._size
				&& (suffix._size == 0 || TraitsType::compare(_data + (_size - suffix._size), suffix._data, suffix._size) == 0);
		}

		[[nodiscard]] constexpr bool EndsWith(CharType ch) const noexcept
		{
			return !IsEmpty() && TraitsType::eq(_data[_size - 1], ch);
		}

		[[nodiscard]] constexpr bool Contains(TStringView substr) const noexcept
		{
			return Find(substr) != npos;
		}

		/** 部分文字列を探し、先頭インデックスを返す。見つからなければnpos。 */
		[[nodiscard]] constexpr size_type Find(TStringView needle, size_type startPos = 0) const noexcept
		{
			if (needle._size == 0)
			{
				return startPos <= _size ? startPos : npos;
			}
			if (needle._size > _size)
			{
				return npos;
			}
			for (size_type i{ startPos }; i + needle._size <= _size; ++i)
			{
				if (TraitsType::compare(_data + i, needle._data, needle._size) == 0)
				{
					return i;
				}
			}
			return npos;
		}

		[[nodiscard]] constexpr size_type Find(CharType ch, size_type startPos = 0) const noexcept
		{
			for (size_type i{ startPos }; i < _size; ++i)
			{
				if (TraitsType::eq(_data[i], ch))
				{
					return i;
				}
			}
			return npos;
		}

		/** 末尾側から部分文字列を探す。見つからなければnpos。 */
		[[nodiscard]] constexpr size_type RFind(TStringView needle) const noexcept
		{
			if (needle._size == 0)
			{
				return _size;
			}
			if (needle._size > _size)
			{
				return npos;
			}
			for (size_type i{ _size - needle._size + 1 }; i-- > 0; )
			{
				if (TraitsType::compare(_data + i, needle._data, needle._size) == 0)
				{
					return i;
				}
			}
			return npos;
		}

		//--- STL互換の小文字エイリアス(std::basic_string_view からの移行を容易にする)

		[[nodiscard]] constexpr bool empty() const noexcept { return IsEmpty(); }
		[[nodiscard]] constexpr const CharType& front() const { return Front(); }
		[[nodiscard]] constexpr const CharType& back() const { return Back(); }
		[[nodiscard]] constexpr bool starts_with(TStringView prefix) const noexcept { return StartsWith(prefix); }
		[[nodiscard]] constexpr bool starts_with(CharType ch) const noexcept { return StartsWith(ch); }
		[[nodiscard]] constexpr bool ends_with(TStringView suffix) const noexcept { return EndsWith(suffix); }
		[[nodiscard]] constexpr bool ends_with(CharType ch) const noexcept { return EndsWith(ch); }
		[[nodiscard]] constexpr TStringView substr(size_type position, size_type count = npos) const { return SubStr(position, count); }
		[[nodiscard]] constexpr size_type find(TStringView needle, size_type startPos = 0) const noexcept { return Find(needle, startPos); }
		[[nodiscard]] constexpr size_type find(CharType ch, size_type startPos = 0) const noexcept { return Find(ch, startPos); }
		[[nodiscard]] constexpr size_type rfind(TStringView needle) const noexcept { return RFind(needle); }
		[[nodiscard]] constexpr int compare(TStringView other) const noexcept { return Compare(other); }

		/** setに含まれるいずれかの文字が現れる最後の位置。std::basic_string_view::find_last_of相当。 */
		[[nodiscard]] constexpr size_type FindLastOf(TStringView set, size_type startPos = npos) const noexcept
		{
			if (_size == 0 || set._size == 0)
			{
				return npos;
			}
			size_type i{ startPos < _size ? startPos + 1 : _size };
			while (i-- > 0)
			{
				for (size_type j{ 0 }; j < set._size; ++j)
				{
					if (TraitsType::eq(_data[i], set._data[j]))
					{
						return i;
					}
				}
			}
			return npos;
		}

		[[nodiscard]] constexpr size_type FindLastOf(CharType ch, size_type startPos = npos) const noexcept
		{
			return FindLastOf(TStringView{ &ch, 1 }, startPos);
		}

		[[nodiscard]] constexpr size_type find_last_of(TStringView set, size_type startPos = npos) const noexcept { return FindLastOf(set, startPos); }
		[[nodiscard]] constexpr size_type find_last_of(CharType ch, size_type startPos = npos) const noexcept { return FindLastOf(ch, startPos); }

		//--- 比較演算子(hidden friend。const CharType*やリテラルとも暗黙変換で比較できる。
		// フリーのテンプレート関数だとリテラル側がTStringViewに推論されないため friend にする)。

		[[nodiscard]] friend constexpr bool operator==(TStringView lhs, TStringView rhs) noexcept
		{
			return lhs.Equals(rhs);
		}

		[[nodiscard]] friend constexpr std::strong_ordering operator<=>(TStringView lhs, TStringView rhs) noexcept
		{
			const int result{ lhs.Compare(rhs) };
			return result < 0 ? std::strong_ordering::less
				: result > 0 ? std::strong_ordering::greater
				: std::strong_ordering::equal;
		}

	private:
		[[nodiscard]] static constexpr CharType ToLowerAscii(CharType ch) noexcept
		{
			return (ch >= static_cast<CharType>('A') && ch <= static_cast<CharType>('Z'))
				? static_cast<CharType>(ch + (static_cast<CharType>('a') - static_cast<CharType>('A')))
				: ch;
		}

		const CharType* _data{ nullptr };
		size_type _size{ 0 };
	};

	//--- 文字型ごとの別名(UE: FAnsiStringView / FWideStringView / FUtf8StringView 相当)。
	// 既存の zen::StringView(=std::string_view, String.h)とは衝突させない。
	using AnsiStringView = TStringView<char>;
	using WideStringView = TStringView<wchar_t>;
	using Utf8StringView = TStringView<char8_t>;
}

//--- 連想コンテナのキーに使えるようハッシュを提供する(std::basic_string_viewのハッシュへ委譲)。
template<typename CharType>
struct std::hash<zen::TStringView<CharType>>
{
	[[nodiscard]] size_t operator()(zen::TStringView<CharType> view) const noexcept
	{
		return std::hash<std::basic_string_view<CharType>>{}(
			std::basic_string_view<CharType>{ view.GetData(), view.Len() });
	}
};
