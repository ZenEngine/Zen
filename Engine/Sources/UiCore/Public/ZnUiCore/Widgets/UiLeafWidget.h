#pragma once

#include <ZnUiCore/Widgets/UiWidget.h>

namespace zen::ui
{
	/**
	* 利用者が設定する子を持たないウィジェットの基底(テキスト・画像・スライダー等)。
	*
	* 分類が決めるのは**データとしての子**(マークアップの children)だけ。内部部品(描画用の子など)を持つのは
	* 自由で、それは GetChildren / GetDataChildren の区別が担う。子を受け取る契約をここで固定する(派生で変えない)。
	*/
	ZNCLASS()
	class ZNUICORE_API UiLeafWidget : public UiWidget
	{
		ZEN_REFLECT_BODY()
	public:
		[[nodiscard]] bool AcceptsChildren() const noexcept final;
		[[nodiscard]] uint32_t GetMaxDataChildren() const noexcept final;
		[[nodiscard]] UiChildList GetDataChildren() const noexcept final;
	};
}
