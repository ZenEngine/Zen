#include <ZnUiCore/Serialization/UiAuthoringPath.h>
#include <ZnUiCore/Widgets/UiWidget.h>

#include <memory>

namespace zen::ui::UiAuthoringPath
{
	namespace
	{
		[[nodiscard]] bool IsShown(const UiWidget& widget) noexcept
		{
			const UiVisibility visibility{ widget.GetVisibility() };
			return visibility != UiVisibility::Hidden && visibility != UiVisibility::Collapsed;
		}

		[[nodiscard]] UiWidget* PickIn(UiWidget& widget, const Vector2f point)
		{
			if (!IsShown(widget))
			{
				return nullptr;
			}
			const bool inside{ widget.GetArrangedRect().Contains(point) };
			// クリップする親の外は見えていない = 子も探さない。クリップしない親からはみ出した子は描かれているので選べる
			// (デザイン時に配置領域の外へ動かした部品を掴み直せる)。
			if (!inside && widget.ClipsChildren())
			{
				return nullptr;
			}
			// 後の子ほど手前に描かれる = 末尾から探す。
			const UiChildList children{ widget.GetDataChildren() };
			for (std::size_t i{ children.size() }; i-- > 0;)
			{
				if (UiWidget* const hit{ PickIn(*children[i], point) })
				{
					return hit;
				}
			}
			return inside ? &widget : nullptr;
		}
	}

	UiWidget* PickAt(UiWidget& root, const Vector2f point)
	{
		return PickIn(root, point);
	}

	bool PathOf(const UiWidget& root, const UiWidget& widget, TArray<uint32_t>& outPath)
	{
		outPath.Reset();
		for (const UiWidget* current{ &widget }; current != &root; current = current->GetParent())
		{
			const UiWidget* const parent{ current->GetParent() };
			if (parent == nullptr)
			{
				outPath.Reset();
				return false; // root の配下ではない
			}
			const UiChildList siblings{ parent->GetDataChildren() };
			uint32_t index{ UINT32_MAX };
			for (std::size_t i{ 0 }; i < siblings.size(); ++i)
			{
				if (siblings[i] == current)
				{
					index = static_cast<uint32_t>(i);
					break;
				}
			}
			if (index == UINT32_MAX)
			{
				outPath.Reset();
				return false; // 内部部品(スクロールバー等)はマークアップのノードではない
			}
			outPath.Insert(0, index);
		}
		return true;
	}

	UiWidget* Resolve(UiWidget& root, const Span<const uint32_t> path)
	{
		UiWidget* current{ &root };
		for (const uint32_t index : path)
		{
			const UiChildList children{ current->GetDataChildren() };
			if (index >= children.size())
			{
				return nullptr;
			}
			current = children[index];
		}
		return current;
	}

	String ToString(const Span<const uint32_t> path)
	{
		String text{};
		for (std::size_t i{ 0 }; i < path.size(); ++i)
		{
			if (i > 0)
			{
				text += u8'/';
			}
			uint32_t value{ path[i] };
			char8_t digits[10]{};
			int count{ 0 };
			do
			{
				digits[count++] = static_cast<char8_t>(u8'0' + value % 10);
				value /= 10;
			} while (value != 0);
			while (count > 0)
			{
				text += digits[--count];
			}
		}
		return text;
	}

	bool Parse(const StringView text, TArray<uint32_t>& outPath)
	{
		outPath.Reset();
		if (text.IsEmpty())
		{
			return true;
		}
		uint64_t value{ 0 };
		bool haveDigit{ false };
		for (std::size_t i{ 0 }; i <= text.size(); ++i)
		{
			if (i == text.size() || text[i] == u8'/')
			{
				if (!haveDigit)
				{
					outPath.Reset();
					return false; // 空の段("0//1" や末尾 '/')
				}
				outPath.Add(static_cast<uint32_t>(value));
				value = 0;
				haveDigit = false;
				continue;
			}
			if (text[i] < u8'0' || text[i] > u8'9')
			{
				outPath.Reset();
				return false;
			}
			value = value * 10 + static_cast<uint64_t>(text[i] - u8'0');
			if (value > UINT32_MAX)
			{
				outPath.Reset();
				return false;
			}
			haveDigit = true;
		}
		return true;
	}
}
