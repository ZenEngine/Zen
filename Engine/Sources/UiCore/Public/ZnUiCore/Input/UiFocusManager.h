#pragma once

#include <ZnUiCore/Input/UiEvents.h>
#include <ZnUiCore/UiCoreApi.h>

namespace zen::ui
{
	class UiWidget;

	/**
	* キーボード/ゲームパッドのフォーカスの単一の真実源(UiRoot が1個持つ)。
	*
	* MVP のナビゲーション: focusable な可視ウィジェットをツリー順に並べ、
	* Up/Left=前、Down/Right=次(端は wrap)。Accept はフォーカス中ウィジェットの OnNavAccept。
	* 方向つき2次元ナビ(最近傍探索)は後続。
	*/
	class ZNUICORE_API UiFocusManager final
	{
	public:
		void SetFocus(UiWidget* widget);
		[[nodiscard]] UiWidget* GetFocused() const noexcept { return _focused; }

		/** contentRoot 配下の focusable を対象にナビゲーションを実行する。 */
		void Navigate(UiNavAction action, UiWidget* contentRoot);

		/** widget(unmount/破棄)がフォーカス中なら外す。 */
		void ClearIfFocused(UiWidget& widget) noexcept;

	private:
		UiWidget* _focused{ nullptr };
	};
}
