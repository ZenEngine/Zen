#pragma once

#include <ZnCore/AssertionMacros.h>
#include <ZnCore/Containers/Span.h>

#include <cstddef>
#include <iterator>
#include <memory>

namespace zen::ui
{
	class UiWidget;

	/**
	* 子の列挙(非所有のビュー)。**所有と列挙を分ける**ための型: 所有は各ウィジェットが unique_ptr で好きな形に持ち
	* (配列・単独の中身・内部部品を別メンバに)、列挙はそれらの区間をつないで UiWidget* として見せる。
	*
	* - 区間 = `Span<const std::unique_ptr<UiWidget>>`。単独メンバは `Of(member)`、つなぐのは `Then`(最大 kMaxSegments 区間)。
	* - 単独メンバ(`Of`)が空なら飛ばす = 列挙に現れず size() にも数えない。**配列の区間に空の要素は置かない**
	*   (従来どおり。これで size() / operator[] は区間数ぶんの手間で済み、逆順走査のヒット判定が重くならない)。
	* - 確保しない値型。ビューなので、持ち主の構造を変えたら取り直すこと(走査中に子を増減しない = 従来の規約と同じ)。
	*/
	class UiChildList final
	{
	public:
		using Segment = Span<const std::unique_ptr<UiWidget>>;
		static constexpr std::size_t kMaxSegments{ 4 };

		class Iterator final
		{
		public:
			using iterator_category = std::forward_iterator_tag;
			using value_type = UiWidget*;
			using difference_type = std::ptrdiff_t;
			using pointer = UiWidget* const*;
			using reference = UiWidget*;

			Iterator() noexcept = default;

			[[nodiscard]] UiWidget* operator*() const noexcept { return _list->_segments[_segment][_index].get(); }

			Iterator& operator++() noexcept
			{
				++_index;
				SkipEmpty();
				return *this;
			}

			Iterator operator++(int) noexcept
			{
				Iterator previous{ *this };
				++*this;
				return previous;
			}

			[[nodiscard]] bool operator==(const Iterator& other) const noexcept
			{
				return _segment == other._segment && _index == other._index;
			}

		private:
			friend class UiChildList;

			Iterator(const UiChildList& list, const std::size_t segment) noexcept
				: _list{ &list }
				, _segment{ segment }
			{
				SkipEmpty();
			}

			void SkipEmpty() noexcept
			{
				while (_segment < _list->_count)
				{
					const Segment& current{ _list->_segments[_segment] };
					if (_index < current.size() && !IsEmptyMember(current))
					{
						return;
					}
					++_segment;
					_index = 0;
				}
				_index = 0;	// end = (_count, 0)
			}

			const UiChildList* _list{ nullptr };
			std::size_t _segment{ 0 };
			std::size_t _index{ 0 };
		};

		constexpr UiChildList() noexcept = default;

		/** 連続した子の配列(TArray の中身など)。 */
		UiChildList(const Segment segment) noexcept
		{
			Append(segment);
		}

		/** 単独で持つ子 1 つ(空なら何も列挙しない)。 */
		[[nodiscard]] static UiChildList Of(const std::unique_ptr<UiWidget>& member) noexcept
		{
			return UiChildList{ Segment{ &member, 1u } };
		}

		/** 後ろへつなぐ(後の子ほど手前 = 描画順・ヒット判定の逆順の規約はそのまま)。 */
		[[nodiscard]] UiChildList Then(const UiChildList& next) const noexcept
		{
			UiChildList joined{ *this };
			for (std::size_t i{ 0 }; i < next._count; ++i)
			{
				joined.Append(next._segments[i]);
			}
			return joined;
		}

		[[nodiscard]] Iterator begin() const noexcept { return Iterator{ *this, 0 }; }
		[[nodiscard]] Iterator end() const noexcept { return Iterator{ *this, _count }; }

		/** 子の数(空の単独メンバは数えない)。 */
		[[nodiscard]] std::size_t size() const noexcept
		{
			std::size_t count{ 0 };
			for (std::size_t i{ 0 }; i < _count; ++i)
			{
				count += IsEmptyMember(_segments[i]) ? 0u : _segments[i].size();
			}
			return count;
		}

		[[nodiscard]] bool empty() const noexcept { return size() == 0; }

		/** index 番目の子(範囲外は assert・nullptr)。 */
		[[nodiscard]] UiWidget* operator[](const std::size_t index) const noexcept
		{
			std::size_t remaining{ index };
			for (std::size_t i{ 0 }; i < _count; ++i)
			{
				const Segment& segment{ _segments[i] };
				const std::size_t length{ IsEmptyMember(segment) ? 0u : segment.size() };
				if (remaining < length)
				{
					return segment[remaining].get();
				}
				remaining -= length;
			}
			ZEN_ASSERT_MSG(false, u8"UiChildList: 範囲外の子");
			return nullptr;
		}

	private:
		/** 空として飛ばすのは 1 要素の区間(単独メンバ)の空だけ。 */
		[[nodiscard]] static bool IsEmptyMember(const Segment& segment) noexcept
		{
			return segment.size() == 1 && segment[0] == nullptr;
		}

		void Append(const Segment segment) noexcept
		{
			if (segment.empty())
			{
				return;
			}
			ZEN_ASSERT_MSG(_count < kMaxSegments, u8"UiChildList: 区間が多すぎる");
			if (_count < kMaxSegments)
			{
				_segments[_count++] = segment;
			}
		}

		Segment _segments[kMaxSegments]{};
		std::size_t _count{ 0 };
	};
}
